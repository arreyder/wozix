; direct.s -- the ProDOS-free kernel's glue and __init code (A2-879).
;
; VRES ($1000, resident): $BF00 jumps here. An MLI call (JSR $BF00, command,
; parameter pointer) is passed to pdos.c in the VFS bank, with the serial
; port's RTS held while the disk masks interrupts.
; INIT ($A800, run once): what ProDOS and its loaders did -- global page,
; language-card segment, vectors, the VFS mount -- then the boot messages.
; The area is the kernel's io_buffer pool, so the code is gone after boot.
;
; Entered from a2boot (boot-info block at $0300, see os/maux/a2boot).
        .setcpu "65C02"
        .include "vfsp1.inc"
        .include "spblk.inc"
        .include "bulkio.inc"
        .include "kbind.inc"            ; generated from the kernel listing

        .import vfs_call, vfs_p1_install, vfs_cur_bank, sp_vfs_unit
        .export COPYOUT_ENTRY
COPYOUT_ENTRY = K_COPYOUT_ENTRY

PD_MOUNT    = $F0
MLIPTR      = $48               ; ProDOS's own zero page, which the kernel
                                ; never uses
RWBANK      = $C073
KBD_STRB    = $C010

BI          = $0300
BI_VERSION  = 4
BI_CPU      = 6
BI_MACHINE  = 7
BI_HW       = 8
BI_BANKS    = 9
BI_SLOT     = 10
BI_UNIT     = 11
BI_SP_ENTRY = 12
BI_FS_START = 16
BI_COLS     = 19
BI_FLAGS    = 20
BI_BAUDCODE = 21
BI_BAUD     = 22
BI_BADBANK  = 35
BI_SLOTS    = 26
BI_SIZE     = BI_BADBANK+1      ; fixed fields copied to init-local storage
BI_CMDLINE  = BI+36            ; 64 bytes remain in the original boot info
BIF_SINGLE  = $01
BIF_QUIET   = $02
BIF_VERBOSE = $04
BIF_SERIAL  = $08
BIF_TIMER_OFF = $10

KSEG_STAGE  = $B400             ; the image places KSEG here
KSEG_DEST   = $D400
KSEG_PAGES  = 12
LSEG2_STAGE = $1B00             ; LSEG2 (A2-964): staged in the loop-mount buffers, which the
LSEG2_DEST  = $D000             ; direct kernel does not use before __init is done; it goes
LSEG2_PAGES = 4                 ; below KSEG, in the same bank
LC_LEN      = 192               ; COPYIN_LC (copyin.s), staged by the image at LC_STAGE
LC_STAGE    = $0A00             ; ... in a segment of its own (A2-933): the init buffer it
                                ; used to be staged in moved up with the BSS (A2-929)
ENTRY       = $2000
MIN_BANKS   = 4                 ; A2-1108/A2-1122: the STRUCTURAL floor
                                ; (annex + pid + parking + VFS).  A shell
                                ; needs 7 banks; 8 add the tmpfs.
PROBE_CELL  = $9000             ; the kernel's RamWorks census signs this byte
                                ; of every bank (PBP_ADDR), bank 59 included

; ---------------------------------------------------------------- resident
        .segment "VHDR"
; The kernel calls VRES's table by address (VSEG_REQ, VSEG_NEW, VSEG_PATH,
; VREQ). There is no Bank-59 path mount here, so every probe misses and the
; kernel takes its MLI lane.
        jmp dv_novfs            ; $1000 VSEG_REQ
        rts                     ; $1003 VSEG_NEW
        nop
        nop
        sec                     ; $1006 VSEG_PATH: not a VFS path
        rts
        nop
        .res 16                 ; $1009 VREQ
        jmp dv_mli              ; $1019: from $BF00
        jmp dv_reboot           ; $101C: inc/direct.equ DV_REBOOT
        .assert * = VFS_IRQ_GAP, lderror, "page-1 gap address"
        jmp vfs_irq_gap         ; $101F, shared Bank-59 template

        .segment "CODE"
; VSEG_REQ clears K_NOSWITCH on the way out and returns the error in A/Z/C.
dv_novfs:
        stz K_NOSWITCH
        lda #$45                ; volume not found
        sec
        rts

; ProDOS MLI: in  JSR; command; parameter list address
;             out A = 0 and C = 0, or A = error and C = 1; X, Y, I kept
dv_mli:
        php
        sei
        stx dv_x
        sty dv_y
        pla
        sta dv_p
        pla                     ; the JSR's last byte
        sta MLIPTR
        clc
        adc #3                  ; return past the three inline bytes
        tax
        pla
        sta MLIPTR+1
        adc #0
        pha
        phx
        ldy #3
        lda (MLIPTR),y
        sta dv_req+3
        dey
        lda (MLIPTR),y
        sta dv_req+2
        dey
        lda (MLIPTR),y
        sta dv_req
        cmp #$65                ; QUIT
        beq dv_reboot
        lda K_NOSWITCH
        pha
        inc K_NOSWITCH
        jsr K_SER_GATE
        jsr dv_send
        ; The enclosing syscall keeps RTS held until KRN_EXIT.
        pla
        sta K_NOSWITCH
        ldx dv_x
        ldy dv_y
        lda dv_p
        and #$04
        bne :+
        cli
:       lda dv_err
        beq :+
        sec
        rts
:       clc
        rts

gap_bank = K_CURBANK
        .include "../vfs/irq-gap.inc"

; BYE, QUIT and Ctrl-Reset: silence, close the files, put the vectors back,
; then a cold start, which boots the card. The card's boot code runs with
; interrupts on (CLI): a source left armed would fire into the dead kernel
; through ($03FE).
dv_reboot:
        sei
        cld
        ldx #$FF
        txs
        stz RWBANK
        stz $C008               ; ALTZP off
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        bit $C082               ; ROM (the mouse firmware may be called)
        stz vfs_cur_bank
        stz K_CURBANK
        inc K_NOSWITCH          ; no switch from a tick
        jsr dv_quiet            ; before the gap in the call below
        lda #$CC                ; CLOSE, every file
        sta dv_req
        lda #<dv_all
        sta dv_req+2
        lda #>dv_all
        sta dv_req+3
        jsr dv_send
        jsr dv_restore
        stz $03F4               ; not a warm start
; A2-1294: the ordinary cold start, or K_BYE_CHAIN when `bye -u N` asked
; for a SmartPort unit -- K_BYE_FINISH is the kernel's 2-byte cell
; (byeunit.s), K_COLD as the image loads it (K_COLD is the real
; `jmp ($FFFC)`). The chain routine reads block 0 of the unit, leaves
; the handoff and enters $0801; every other caller of dv_reboot (ProDOS
; QUIT, the $03F2 vector) takes the cold start.
        jmp (K_BYE_FINISH)

; every interrupt source off
dv_quiet:
        jsr K_TMR_QUIESCE       ; the kernel's tick: mouse VBL or the 6522's T1
        lda #$7F                ; IER, bit 7 clear: disable the rest of both
        sta $C40E               ; VIAs of a Mockingboard in slot 4 (a write to
        sta $C48E               ; another card's ROM space does nothing)
        lda K_SER_PRESENT
        beq @done
        lda K_SER_BASELO        ; +1 = STATUS: a write there is a programmed
        inc a                   ; reset (receive interrupt off, DTR off)
        sta @ssc+1
@ssc:   stz $C0F9
@done:  rts

; $03FE and the language card's $FFFE as __init found them
dv_restore:
        lda dv_vec
        sta $03FE
        lda dv_vec+1
        sta $03FF
        bit $C083
        bit $C083
        lda dv_vec+2
        sta $FFFE
        lda dv_vec+3
        sta $FFFF
        bit $C082
        rts

; the request in dv_req to the VFS bank, with who is asking: the caller's pid,
; uid (two bytes) and gid in bytes 4-7 (A2-893). The mailbox is Main $BF10,
; ProDOS's device vector table, so its eight bytes are exchanged with the
; request and exchanged back after.
dv_send:
        lda dv_req
        cmp #$80
        beq dv_read
        ldx K_CURPID
        stx dv_req+4
        lda K_UID_LO,x
        sta dv_req+5
        lda K_UID_HI,x
        sta dv_req+6
        lda K_GID,x
        sta dv_req+7
        jsr dv_swap
        lda K_CURBANK
        sta vfs_cur_bank
        jsr vfs_call
        sta dv_err
dv_swap:
        ldx #7
:       lda $BF10,x
        tay
        lda dv_req,x
        sta $BF10,x
        tya
        sta dv_req,x
        dex
        bpl :-
        rts

; READ_BLOCK from the kernel's fixed block list. Only published units
; may select a vector. sp_buf and sp_blk form the contiguous SmartPort
; parameters. Restore the root dispatch before any filesystem operation.
; WRITE_BLOCK still takes the normal E_NODEV path through pdos.c.
dv_read:
        .assert sp_blk = sp_buf + 2, lderror, "SmartPort list layout"
        lda K_PML_RDBLK_PRM+1
        ldx $BF31
@find:  cmp $BF32,x
        beq @found
        dex
        bpl @find
        lda #$28
        bra @done
@found: lsr a
        lsr a
        lsr a
        tax                     ; DSSS * 2
        ldy #3
@args:  lda K_PML_RDBLK_PRM+2,y
        sta sp_buf,y
        dey
        bpl @args
        stz sp_blk+2
        lda sp_entry
        pha
        lda sp_entry+1
        pha
        lda $BF10,x
        sta sp_entry
        lda $BF11,x
        sta sp_entry+1
        cpx #16
        lda #1
        adc #0                  ; D=0/1 -> unit 1/2
        jsr sp_read_blk512
        plx
        stx sp_entry+1
        plx
        stx sp_entry
@done:  sta dv_err
        rts

        .segment "DATA"
; Private scratch between the MLI jump and device vectors, and at the top of
; the page (no ProDOS interrupt code lives there here). Cleared by global_page
; before the first call; the request is eight bytes now (A2-893).
dv_req  = $BF04
dv_err  = $BF0C
dv_p    = $BF0D
dv_x    = $BF0E
dv_y    = $BF0F
gap_cpy = $BFE0                 ; 6 bytes
dv_vec  = $BFE6                 ; 4: $03FE and LC $FFFE before the kernel's
dv_all  = $BFEA                 ; 2: CLOSE parameter list, 1, 0 (ref 0)

; ---------------------------------------------------------------- __init
        .segment "IHDR"
        jmp init                ; $A800: the A2K1 entry
        jmp bootmsg             ; $A803: inc/direct.equ DV_BOOTMSG

        .segment "ICODE"
init:
        sei
        cld
        ldx #$FF
        txs
        lda #>KSEG_STAGE        ; first: it is staged up to $BFFF, where the
        ldy #>KSEG_DEST
        ldx #KSEG_PAGES
        jsr lc_copy
        lda #>LSEG2_STAGE       ; and LSEG2, before anything uses $1B00
        ldy #>LSEG2_DEST
        ldx #LSEG2_PAGES
        jsr lc_copy
        ldx #BI_SIZE-1          ; BSS below is (A2-929), and bi is copied after
:       lda BI,x
        sta bi,x
        dex
        bpl :-
        lda bi
        cmp #'A'
        bne no_bi
        lda bi+BI_VERSION
        cmp #1
        bne no_bi
        lda bi+BI_BANKS
        cmp #MIN_BANKS
        bcc few_banks
        lda bi+BI_FS_START
        ora bi+BI_FS_START+1
        ora bi+BI_FS_START+2
        bne no_bi

        lda #>LC_STAGE
        ldy #>K_COPYIN_LC
        ldx #2
        jsr lc_copy
        jsr global_page
        jsr vectors
        jsr vfs_mount
        jsr cell_ptr            ; the image is loaded before the census, so
        jsr COPYIN_ENTRY        ; keep the byte it will overwrite
        stz RWBANK
        jsr console
        jsr shell
        jsr drvload
        lda bi+BI_FLAGS
        and #BIF_SINGLE
        beq :+
        lda #$60                ; RTS: no /etc/rc
        sta K_INIT_RC
:       lda bi+BI_FLAGS
        and #BIF_TIMER_OFF
        beq :+
        lda #3                  ; cooperative mode, no timer source
        sta K_TIMER_FORCE
:       jmp ENTRY

no_bi:
        ldx #<m_nobi
        ldy #>m_nobi
        bra halt
few_banks:
        ldx #<m_banks
        ldy #>m_banks
        bra halt
no_root:
        ldx #<m_noroot
        ldy #>m_noroot
; a message on the last line of the 40-column page, as a2boot leaves it
halt:   stx MLIPTR
        sty MLIPTR+1
        bit $C082
        sta $C00C               ; 40 columns
        sta $C000               ; 80STORE off
        bit $C054               ; page 1
        ldy #0
:       lda (MLIPTR),y
        beq :+
        ora #$80
        sta $07D0,y
        iny
        bne :-
:       bra :-

; the ProDOS global page, as far as the kernel reads it
global_page:
        ldx #0
:       stz $BF00,x
        inx
        bne :-
        lda #$4C
        sta $BF00
        lda #<$1019
        sta $BF01
        lda #>$1019
        sta $BF02
        lda #$B2                ; //e, 128K, 80 columns
        sta $BF98
        lda #1
        sta dv_all
        rts

; KSEG and LSEG2 to language-card bank 2 (the kernel's LCBANK1_RAM), and COPYIN_LC (A2-909,
; the long copy of COPYIN_ENTRY) to the card's common half, before anything calls COPYIN_ENTRY
; with the card reading RAM. COPYIN_LC is staged at $0A00 by a segment of its own (A2-933; free
; until the kernel runs and outside the SmartPort buffer). Its page and
; the bulk I/O page go to $E000-$E1FF, below the driver arena. lc_copy: X pages from page A to page Y of the card.
        .assert (<KSEG_STAGE | <KSEG_DEST | <LC_STAGE | <K_COPYIN_LC | <LSEG2_STAGE | <LSEG2_DEST) = 0, error, "the copy keeps page-aligned addresses"
lc_copy:
        stz MLIPTR
        sta MLIPTR+1
        stz MLIPTR+2
        sty MLIPTR+3
copy_lc:
        bit $C083
        bit $C083
        ldy #0
:       lda (MLIPTR),y
        sta (MLIPTR+2),y
        iny
        bne :-
        inc MLIPTR+1
        inc MLIPTR+3
        dex
        bne :-
        bit $C082
        rts

; the copy stubs' cells for one byte between PROBE_CELL in bank 59 and
; probe_byte, and bank 59 selected
cell_ptr:
        lda #<PROBE_CELL
        sta K_CPY_PROC
        lda #>PROBE_CELL
        sta K_CPY_PROC+1
        lda #<probe_byte
        sta K_CPY_MAIN
        lda #>probe_byte
        sta K_CPY_MAIN+1
        lda #1
        sta K_CPY_LEN
        lda $54                 ; the VFS placement (A2-1108)
        sta RWBANK
        rts

; IRQs reach the kernel's shim from ROM ($03FE) or from the card ($FFFE);
; Ctrl-Reset reboots.
vectors:
        bit $C083
        bit $C083
        ldx #1
:       lda $03FE,x             ; kept for dv_restore
        sta dv_vec,x
        lda $FFFE,x
        sta dv_vec+2,x
        dex
        bpl :-
        lda #$60                ; RTS where ProDOS left one: card firmware
        sta $FF58               ; calls it to find its slot, and ROM is out
        lda #<BULK_IRQ
        sta $FFFE
        lda #>BULK_IRQ
        sta $FFFF
        lda #<K_MAIN_IRQ_SHIM
        sta $03FE
        lda #>K_MAIN_IRQ_SHIM
        sta $03FF
        bit $C082
        lda #<dv_reboot
        sta $03F2
        lda #>dv_reboot
        sta $03F3
        eor #$A5
        sta $03F4
        rts

vfs_mount:
        jsr K_INSTALL_COPY      ; page-1 copy stub, needed below
        stz vfs_cur_bank
        jsr vfs_p1_install
        bcs no_root_far
        lda #<$0800
        sta sp_buf
        lda #>$0800
        sta sp_buf+1
        jsr devices
        lda $BF31
        bmi no_root_far         ; DEVCNT must name a valid last entry
        lda bi+BI_SLOT          ; mount the card a2boot used
        sta sp_slot
        lda bi+BI_SP_ENTRY
        sta sp_entry
        lda bi+BI_SP_ENTRY+1
        sta sp_entry+1
        lda bi+BI_UNIT
        sta sp_vfs_unit
        lda bi+BI_UNIT
        ldx #0
        jsr sp_status
        bcs no_root_far
        lda $0801
        sta blocks
        lda $0802
        sta blocks+1
        lda $0803
        sta blocks+2
        stz blocks+3
        lda $54                 ; A2-1385: the placement a2boot left ($54
        sta blocks+4            ; the VFS, $53 the tmpfs, $FF = none), so the
        lda $53                 ; VFS can put the RamWorks split in the line
        sta blocks+5
        lda #PD_MOUNT
        sta dv_req
        lda bi+BI_SLOT
        sta dv_req+1
        lda #<blocks
        sta dv_req+2
        lda #>blocks
        sta dv_req+3
        stz K_CURBANK
        jsr dv_send
        lda dv_err
        beq :+
        cmp #$DD                ; mounted, but the volume was not clean (A2-902)
        bne no_root_far
        sta blocks+3            ; the boot log says so
:       rts
no_root_far:
        jmp no_root

; a2boot already classified the slots. Ask each SmartPort about the two
; drives representable by /dev/sNdM. DEVCNT holds the last list index.
devices:
        dec $BF31
        ldx #7
@slot:  lda bi+BI_SLOTS,x
        cmp #1                  ; BIS_SMARTPORT
        bne @next
        stx sp_slot
        txa
        ora #$C0
        sta sp_entry+1
        sta @entry+2
@entry: lda $C7FF
        clc
        adc #3
        bcs @next
        sta sp_entry
        txa
        asl a
        asl a
        asl a
        asl a
@drive: pha                     ; DSSS0000, firmware clobbers registers
        asl a
        lda #1
        adc #0
        ldx #0
        jsr sp_status
        bcs @skip
        lda $0800
        and #$B0                ; block, readable, online
        cmp #$B0
        bne @skip
        pla
        inc $BF31
        ldx $BF31
        sta $BF32,x
        pha
        lsr a
        lsr a
        lsr a
        tax
        lda sp_entry
        sta $BF10,x
        lda sp_entry+1
        sta $BF11,x
@skip:  pla
        eor #$80
        bmi @drive
        ldx sp_slot
@next:  dex
        bne @slot
        rts

; 80 or 40 columns: the kernel's own boot flags (PT cells, above the image)
console:
        ldx #$17
:       stz K_PT_HOLD,x
        dex
        bpl :-
        lda bi+BI_COLS
        cmp #80
        bne :+
        lda #$E8
        sta K_PT_N80
        lda #$1C
        sta K_PT_N80+1
        rts
:       lda #$F4
        sta K_PT_F40
        lda #$0A
        sta K_PT_F40+1
        rts

; ------------------------------------------------------------ boot messages
; Built in a buffer, shown on the console (not with "quiet"), copied to the
; serial port with console=serial, and kept in /var/log/dmesg.
bootmsg:
        phx
        phy
        jsr cell_ptr            ; the census is done: repair bank 59
        jsr K_COPYOUT_ENTRY
        lda K_CURBANK
        sta RWBANK
        stz len
        stz len+1
        lda #<text
        sta tail+1
        lda #>text
        sta tail+2
        jsr build
        jsr show
        jsr keep
        ply
        plx
        rts

; append A (7-bit) to the buffer; $0D ends a line
emit:
        ora #$80
tail:   sta text
        inc tail+1
        bne :+
        inc tail+2
:       inc len
        bne :+
        inc len+1
:       rts

; append the NUL-terminated string at A/X (lo/hi)
puts:
        sta str+1
        stx str+2
        ldy #0
str:    lda $FFFF,y
        beq :+
        jsr emit
        iny
        bne str
:       rts

.macro say s
        lda #<s
        ldx #>s
        jsr puts
.endmacro

; "[ OK ] " and the string at A/X: a call is 7 bytes, the two says were 14
okmsg:
        pha
        phx
        say m_ok
        plx
        pla
        jmp puts

; append num (16 bits) in decimal
putnum:
        stz seen
        ldx #0                  ; power index * 2
@digit: ldy #'0'
@sub:   sec
        lda num
        sbc powers,x
        pha
        lda num+1
        sbc powers+1,x
        bcc @done
        sta num+1
        pla
        sta num
        iny
        bra @sub
@done:  pla
        cpy #'0'
        bne @out
        bit seen
        bmi @out
        cpx #8                  ; the last digit always shows
        bne @next
@out:   dec seen
        tya
        phx
        jsr emit
        plx
@next:  inx
        inx
        cpx #10
        bne @digit
        rts

number:                         ; A = low byte, X = high byte
        sta num
        stx num+1
        jmp putnum

; a status line starts "[ OK ] " (or "[FAIL] ")
.macro ok s
        lda #<s
        ldx #>s
        jsr okmsg
.endmacro

build:
        say m_head
        ok m_cpu
        say m_nl
        ; memory: banks * 64 KiB
        lda bi+BI_HW
        and #$08                ; a2boot's quick test passed
        bne :+
        say m_fail
        say m_memt
        lda bi+BI_BADBANK
        ldx #0
        jsr number
        say m_nl
:       ok m_mem
        lda bi+BI_BANKS
        stz num+1
        ldx #6
:       asl a
        rol num+1
        dex
        bne :-
        sta num
        jsr putnum
        say m_kib
        lda bi+BI_BANKS
        ldx #0
        jsr number
        say m_banks2
        ; slots that hold a card we can name
        ok m_slots
        ldx #1
@slot:  lda bi+BI_SLOTS,x
        beq @none
        cmp #6
        bcs @none
        phx
        pha
        lda #' '
        jsr emit
        txa
        ora #'0'
        jsr emit
        lda #':'
        jsr emit
        pla
        asl a
        tax
        lda kinds-2,x
        pha
        lda kinds-1,x
        tax
        pla
        jsr puts
        plx
@none:  inx
        cpx #8
        bne @slot
        say m_nl
        lda K_TIMER_MODE        ; 1 mouse VBL, 2 Mockingboard, 3 none
        cmp #1
        bne :+
        ok m_mouse
        bra @disk
:       cmp #2
        bne :+
        ok m_mb
        bra @disk
:       say m_fail
        say m_notimer
@disk:  ok m_disk
        lda bi+BI_SLOT
        ora #'0'
        jsr emit
        say m_unit
        lda bi+BI_UNIT
        ldx #0
        jsr number
        say m_comma
        lda blocks+1            ; KiB = blocks / 2
        lsr a
        tax
        lda blocks
        ror a
        jsr number
        say m_kibnl
        lda #','                 ; A2-1385: the VFS published the mount
        jsr emit                 ; facts at +6: inodes, the VFS and tmpfs
        lda #' '                 ; banks (the a2boot placement)
        jsr emit
        lda blocks+6
        ldx blocks+7
        jsr number
        say m_nodes2
        lda blocks+8
        ldx #0
        jsr number
        lda blocks+9
        cmp #$FF
        beq @notmp
        say m_tmpfs2
        lda blocks+9
        ldx #0
        jsr number
@notmp: say m_nl
        ok m_root
        lda blocks+3
        beq :+
        say m_dirty
:       ok m_cons
        lda bi+BI_COLS
        ldx #0
        jsr number
        say m_colsw
        lda K_SER_PRESENT
        beq :+
        ok m_serial
:       lda bi+BI_FLAGS
        and #BIF_SERIAL
        beq :+
        ok m_mirror
        lda bi+BI_BAUD+2        ; 65536 and up: 115200 is the only one
        bne @fast
        lda bi+BI_BAUD
        ldx bi+BI_BAUD+1
        jsr number
        bra @baud
@fast:  say m_115200
@baud:  say m_baud
:       lda bi+BI_FLAGS
        and #BIF_VERBOSE
        beq :+
        say m_map
:       jsr drvlines
        ok m_init
        lda have_msh
        beq @sh
        say m_msh
        bra :+
@sh:    say m_sh
:       lda bi+BI_FLAGS
        and #BIF_SINGLE
        beq :+
        say m_single
:       say m_nl
        rts

; /bin/msh is the login shell where the volume has one, else /bin/sh
shell:
        stz have_msh
        jsr $BF00
        .byte $C4               ; GET_FILE_INFO
        .word p_gfi
        bcs :+
        inc have_msh
        rts
:       lda #'s' | $80          ; "/bin/msh" -> "/bin/sh", NUL ended
        sta K_SHBIN_PTH_TXT+5
        lda #'h' | $80
        sta K_SHBIN_PTH_TXT+6
        stz K_SHBIN_PTH_TXT+7
        rts


; ----------------------------------------------------------- micro-drivers
; /lib/drv/*.drv (A2-929; os/maux/direct/drv/drv.inc and the README): a file
; has a header (magic, load address, size, init) and is copied, a page at a
; time, to its link address (on a page boundary) in the card's free RAM
; ($E000-$FEFF) with the card write-enabled, then its init is called. Read through the MLI like any file, so before the kernel
; runs. Only the first directory block (8 wide or 12 narrow files) is looked
; at. A file named in a nodrv= word of the command line (nodrv=nsc, nodrv=all)
; is not opened.
; What happened goes in drvlog, which bootmsg copies into the boot log.
DRV_PAGE    = $E2               ; the first page of the arena, above COPYIN_LC ($E000-$E0BF);
                                ; it ends at $FF00
DRV_HDR     = 24
LOGMAX      = 200
DP          = MLIPTR+4          ; the directory entry
DD          = MLIPTR+2          ; a string, or where the next byte goes in the card

drvload:
        stz drvn
        lda #DRV_PAGE
        sta dnext
        jsr $BF00
        .byte $C8               ; OPEN /lib/drv: no such directory, no drivers
        .word p_odir
        bcs @out
        lda p_odir+5
        sta p_rdir+1
        sta p_close+1
        jsr $BF00
        .byte $CA               ; READ its first block
        .word p_rdir
        php
        jsr $BF00
        .byte $CC
        .word p_close
        plp
        bcs @out
        lda #<(dirbuf+4)        ; A2-1958: the directory's own (header) entry
        sta dent                ; first; it names ROOT/DIR and drventry skips it
        lda #>(dirbuf+4)
        sta dent+1
        lda dirbuf+4+$20        ; its $24 entries per block (13 narrow, 9 wide)
        sta dent_max
@next:  lda dent                ; DP is not kept across the MLI calls
        sta DP
        lda dent+1
        sta DP+1
        lda (DP)                ; a free slot ends the list
        beq @out
        jsr drventry
        lda dirbuf+4+$1F        ; its $23 entry length (39 narrow, 56 wide: the
        clc                     ; A2-1920 wide directory entries); walk with it
        adc dent
        sta dent
        bcc :+
        inc dent+1
:       dec dent_max            ; and no further than the block's slots
        bne @next
@out:   rts

; the file at DP: "NAME.drv" (a directory of that name is opened, read and
; refused as having no header); then nodrv=, load, init, log
drventry:
        lda (DP)                ; storage type and name length; 0: a free slot
        and #$0F
        sta dn
        cmp #5
        bcc @skip               ; at least one character and ".drv"
        sbc #3                  ; carry set: the "." of the suffix
        sta dn3
        tay
        ldx #0
@suf:   lda (DP),y
        cmp suffix,x
        bne @skip
        iny
        inx
        cpx #4
        bne @suf
        bra @named
@skip:  rts
@named: ldx #5                  ; pat = "nodrv=" and the name before ".drv"
:       lda nodrv_all,x
        sta pat,x
        dex
        bpl :-
        ldy #1
        ldx #6
:       lda (DP),y
        sta pat,x
        inx
        iny
        cpy dn3
        bne :-
        stz pat,x
        lda #<pat
        ldx #>pat
        jsr hasword
        bcs @off
        lda #<nodrv_all
        ldx #>nodrv_all
        jsr hasword
        bcc @load
@off:   jsr dok
        lda #<m_off
        ldx #>m_off
        bra dend_line
@load:  ldx #8                  ; path = "/lib/drv/" and the whole name
:       lda drvdir,x
        sta path+1,x
        dex
        bpl :-
        ldy dn
:       lda (DP),y
        sta path+9,y
        dey
        bne :-
        lda dn
        clc
        adc #9
        sta path
        jsr drvfile
        bne @bad
        jmp drvrun
@bad:   pha
        jsr dfail
        lda #<m_rej
        ldx #>m_rej
        jsr dputs
        pla
        ora #'0'
        jsr dput
        lda #$0D
        jmp dput

; "[ OK ] Driver NAME: " or "[FAIL] Driver NAME: " into the log
dok:    lda #<m_ok
        ldx #>m_ok
        bra dpre
dfail:  lda #<m_fail
        ldx #>m_fail
dpre:   jsr dputs
        lda #<m_drv
        ldx #>m_drv
        jsr dputs
        lda #<(pat+6)
        ldx #>(pat+6)
        jsr dputs
        lda #<m_colon
        ldx #>m_colon
        jmp dputs

; the string at A/X, then the end of the line
dend_line:
        jsr dputs
        lda #$0D
        ; fall through

; append A to drvlog; X, Y kept
dput:   phx
        ldx drvn
        cpx #LOGMAX
        bcs @full
        sta drvlog,x
        inc drvn
@full:  plx
        rts

; append the NUL ended string at A/X (lo/hi), or from (DD),y
dputs:
        sta DD
        stx DD+1
        ldy #0
dputz:  lda (DD),y
        beq @done
        jsr dput
        iny
        bne dputz
@done:  rts

; C set if the command line has the word at A/X (lo/hi, NUL ended): the text
; there, then a blank or the end of the line
hasword:
        sta DD
        stx DD+1
        ldx #$FF
@pos:   inx
        lda BI_CMDLINE,x
        beq @no
        phx
        ldy #0
@cmp:   lda (DD),y
        beq @end
        cmp BI_CMDLINE,x
        bne @miss
        inx
        iny
        bne @cmp
@end:   lda BI_CMDLINE,x
        beq @yes
        cmp #$21
        bcc @yes
@miss:  plx
        bra @pos
@yes:   plx
        sec
        rts
@no:    clc
        rts

; open, check and load the file at path; A = 0, or why not: 1 no room in the
; card, 2 bad header, 3 file shorter than it says, 4 I/O error
drvfile:
        jsr $BF00
        .byte $C8
        .word p_ofile
        bcs @io
        lda p_ofile+5
        sta p_rfile+1
        sta p_close+1
        jsr drvimg
        pha
        jsr $BF00
        .byte $CC
        .word p_close
        pla
        rts
@io:    lda #4
        rts

; the next 256 bytes of the file into filbuf; C set if none came
rdchunk:
        jsr $BF00
        .byte $CA
        .word p_rfile
        bcs @e
        lda p_rfile+6
        ora p_rfile+7
        beq @e
        clc
        rts
@e:     sec
        rts

drvimg:
        jsr rdchunk
        bcs @io
        lda p_rfile+7
        bne @big
        lda p_rfile+6
        cmp #DRV_HDR
        bcc @bad                ; not even a header
@big:   ldx #3
:       lda filbuf,x
        cmp magic,x
        bne @bad
        dex
        bpl :-
        lda filbuf+4
        cmp #1
        bne @bad
        bra @begin
@io:    lda #4
        rts
@room:  lda #1
        rts
@bad:   lda #2
        rts
@begin: ldx #8                  ; flags, type, -, load, size, init
:       lda filbuf+5,x
        sta dflags,x
        dex
        bpl :-
        lda dload               ; on a page boundary
        bne @bad
        lda dload+1
        cmp dnext               ; above what is taken
        bcc @room
        ldx dsize+1             ; pages = ceil(size / 256), at least one
        lda dsize
        beq :+
        inx
:       stx dpages
        txa
        beq @bad
        clc
        adc dload+1             ; end page: no carry, and no more than $FF
        bcs @room
        sta dend
        lda dinit+1             ; init within the pages
        cmp dload+1
        bcc @bad
        cmp dend
        bcs @bad
@chunk: lda dload+1             ; MLI reads may clobber DD between chunks
        sta DD+1
        stz DD
        bit $C083               ; read and write RAM, bank 2
        bit $C083
        ldy #0
@cp:    lda filbuf,y
        sta (DD),y
        iny
        cpy p_rfile+6
        bne @cp
        bit $C082
        inc dload+1             ; keep the destination in BSS across MLI calls
        dec dpages
        beq @done
        jsr rdchunk
        bcc @chunk
        lda #3
        rts
@done:  lda dflags              ; resident: the next driver goes above it
        and #1
        beq :+
        lda dend
        sta dnext
:       lda #0
        rts

; call init (the card's RAM readable and writable), log what it said, and set
; the clock from an RTC driver's seconds
drvrun:
        bit $C083
        bit $C083
        jsr callinit
        sta dres
        stx dres+1
        lda #0                  ; C set: the driver failed
        rol a
        beq :+
        jsr dfail
        bra :++
:       jsr dok
:       lda dres
        sta DD
        lda dres+1
        sta DD+1
        ldy #0                  ; its text; an RTC's follows its seconds
        lda dtype
        cmp #1
        bne :+
        ldy #3
@sec:   lda (DD),y
        sta p_clock+10,y
        dey
        bpl @sec
        ldy #4
:       jsr dputz
        bit $C082
        lda #$0D
        jsr dput
        lda dtype
        cmp #1
        bne @rts                ; (seconds of 0: clk_base 0 is "not set" to pdos, a no-op)
        jsr $BF00
        .byte $D8               ; PD_SETATTR whose mask is PD_SA_CLOCK (A2-902)
        .word p_clock
@rts:   rts
callinit:
        jmp (dinit)

; the driver lines of the boot log, into the message being built
drvlines:
        ldx #0
:       cpx drvn
        beq @done
        lda drvlog,x
        jsr emit
        inx
        bne :-
@done:  rts

; console and serial
show:
        lda bi+BI_FLAGS
        and #BIF_SERIAL
        sta mirror
        beq :+
        lda K_SER_PRESENT
        bne :+
        stz mirror
:       lda mirror
        beq :+
        jsr acia_setup
:       jsr each
        rts

each:
        lda #<text
        sta rd+1
        lda #>text
        sta rd+2
        lda len
        sta num
        lda len+1
        sta num+1
ea_next:
        lda num
        ora num+1
        beq ea_done
rd:     lda text
        inc rd+1
        bne :+
        inc rd+2
:       pha
        lda bi+BI_FLAGS
        and #BIF_QUIET
        bne ea_quiet
        pla
        pha
        jsr K_TTY_PUT_BYTE
ea_quiet: pla
        ldx mirror
        beq ea_count
        and #$7F
        jsr acia_out
        cmp #$0D
        bne ea_count
        lda #$0A
        jsr acia_out
ea_count: lda num
        bne :+
        dec num+1
:       dec num
        bra ea_next
ea_done:  rts

; the kernel's SSC at 8N1 and the boot baud rate, polled
acia_setup:
        lda K_SER_BASELO        ; DATA, then STATUS, COMMAND, CONTROL
        sta aco+1
        inc a
        sta act+1
        inc a
        sta acs+1
        inc a
        sta acc+1
        lda bi+BI_BAUDCODE
        ora #$10                ; internal receiver clock
acc:    sta $C0FB               ; CONTROL (the operands are patched above)
        lda #$0B                ; DTR, no IRQ, RTS low
acs:    sta $C0FA               ; COMMAND
        rts
acia_out:
        pha
act:    lda $C0F9               ; STATUS
        and #$10                ; TDRE
        beq act
        pla
aco:    sta $C0F8               ; DATA
        rts

; /var/log/dmesg, through the MLI like any file; no error is fatal
keep:
        jsr $BF00
        .byte $C1               ; remove the last boot's
        .word p_destroy
        jsr $BF00
        .byte $C0
        .word p_create
        jsr $BF00
        .byte $C8
        .word p_open
        bcs :+
        lda p_open+5
        sta p_write+1
        sta p_close+1
        lda len
        sta p_write+4
        lda len+1
        sta p_write+5
        jsr $BF00
        .byte $CB
        .word p_write
        jsr $BF00
        .byte $CC
        .word p_close
:       rts

        .segment "IDATA"
powers:   .word 10000, 1000, 100, 10, 1
kinds:    .word k_sp, k_blk, k_ser, k_mouse, k_other
k_sp:     .byte "smartport", 0
k_blk:    .byte "disk", 0
k_ser:    .byte "serial", 0
k_mouse:  .byte "mouse", 0
k_other:  .byte "card", 0
m_head:   .byte "Wozix 1.0 (maux 65C02)", $0D, 0
m_ok:     .byte "[ OK ] ", 0
m_fail:   .byte "[FAIL] ", 0
m_cpu:    .byte "CPU 65C02", 0
m_memt:   .byte "Memory test bank ", 0
m_mem:    .byte "Memory ", 0
m_kib:    .byte " KiB aux in ", 0
m_banks2: .byte " banks, language card", $0D, 0
m_slots:  .byte "Slots:", 0
m_mouse:  .byte "Timer: mouse card", $0D, 0
m_mb:     .byte "Timer: Mockingboard", $0D, 0
m_notimer: .byte "Timer: NONE, the keyboard will not be read", $0D, 0
m_disk:   .byte "SmartPort slot ", 0
m_unit:   .byte " unit ", 0
m_comma:  .byte ", ", 0
m_kibnl:  .byte " KiB", 0
m_root:   .byte "Mounted / (minix v2, read-write)", $0D, 0
m_nodes2: .byte " inodes, vfs ", 0
m_tmpfs2: .byte ", tmpfs ", 0
m_dirty:  .byte "WARNING: / was not unmounted cleanly", $0D, 0
m_cons:   .byte "Console: ", 0
m_colsw:  .byte " columns", $0D, 0
m_serial: .byte "Serial: slot 2 6551 RTS/CTS irq", $0D, 0
m_mirror: .byte "Boot log also on serial at ", 0
m_115200: .byte "115200", 0
m_baud:   .byte " baud", $0D, 0
m_map:    .byte "map: kernel $2000", $0D, 0
m_init:   .byte "Starting ", 0
m_msh:    .byte "/bin/msh", 0
m_sh:     .byte "/bin/sh", 0
m_single: .byte " (single user)", 0
m_nl:     .byte $0D, 0
m_nobi:   .byte "MAUX: NO BOOT INFO", 0
m_banks:  .byte "MAUX: NEEDS 4 BANKS", 0 ; the structural floor; a shell
                                ; needs 7 banks (A2-1122)
m_noroot: .byte "MAUX: CANNOT MOUNT ROOT", 0
m_drv:    .byte "Driver ", 0
m_colon:  .byte ": ", 0
m_off:    .byte "off", 0
m_rej:    .byte "refused ", 0
suffix:   .byte ".drv"
magic:    .byte "A2DV"
nodrv_all: .byte "nodrv=all", 0
dirname:  .byte 8               ; the name is the first 8 characters of
drvdir:   .byte "/lib/drv/"     ; this, and the path to a file starts with it
p_odir:    .byte 3
          .word dirname
          .word $A800           ; io_buffer: unused, but a real address
          .byte 0
p_rdir:    .byte 4, 0
          .word dirbuf
          .word 512
          .word 0
p_ofile:   .byte 3
          .word path
          .word $A800
          .byte 0
p_rfile:   .byte 4, 0
          .word filbuf
          .word 256
          .word 0
p_clock:   .byte 6              ; the clock, whose mask is PD_SA_CLOCK
          .word dirname         ; (the path is not looked at)
          .byte $80
          .word 0, 0, 0         ; mode, uid, gid
          .dword 0              ; Unix seconds
dmesg:    .byte 14, "/var/log/dmesg"
p_destroy: .byte 1
          .word dmesg
p_create:  .byte 7
          .word dmesg
          .byte $C3, $04
          .word 0
          .byte 1, 0, 0, 0, 0
p_open:    .byte 3
          .word dmesg
          .word $A800           ; io_buffer: unused, but a real address
          .byte 0
p_write:   .byte 4, 0
          .word text
          .word 0, 0
p_close:   .byte 1, 0
mshp:      .byte 8, "/bin/msh"
p_gfi:     .byte 10
          .word mshp
          .res 15

; the BSS is in the kernel's fourth io_buffer ($B400-$B7FF, where KSEG is
; staged until `kseg` has copied it out) and lives until the kernel is done with
; the boot log; the driver loader's buffers are above it and only until the
; kernel starts (its own tables are there)
        .segment "IBSS"
bi:       .res BI_SIZE
blocks:   .res 16               ; PD_MOUNT parms: +0..2 device blocks, +4 the
                                ; VFS bank, +5 the tmpfs bank; the VFS
                                ; publishes +6..10 (A2-1385)
len:      .res 2
num:      .res 2
seen:     .res 1
mirror:   .res 1
probe_byte: .res 1
have_msh: .res 1
drvn:     .res 1
drvlog:   .res LOGMAX
text:     .res 720

        .segment "IBUF"
dirbuf:   .res 512
filbuf:   .res 256
path:     .res 32
pat:      .res 24
dent:     .res 2                ; the directory entry, kept across the MLI calls
dent_max: .res 1                ; A2-1958: the block's $24 slots left to walk
dnext:    .res 1                ; the first free page of the arena
dn:       .res 1
dn3:      .res 1
dws:      .res 1
dflags:   .res 1                ; the header's flags, type, (0), load, size, init
dtype:    .res 1
          .res 1
dload:    .res 2
dsize:    .res 2
dinit:    .res 2
dend:     .res 1
dpages:   .res 1
dres:     .res 2
