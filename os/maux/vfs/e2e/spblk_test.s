; spblk_test.s -- A2-550/A2-559/A2-568 MAME verification of the SmartPort
; block driver (spblk.s) and the no-LC VFS placement (page-1 windows,
; rwmain_asm.s, vfsp1_asm.s, b59stub.s via a Bank-59 handler image).
; Progress marks 30-43 are written to $037C (harness-timestamped).
;
; ProDOS SYS program; never returns to ProDOS (it overwrites LC bank 2).
; Results: one PASS/FAIL line per check on the 40-column screen, and the
; test mailbox at $0300 (docs/architecture/test-mailbox.md):
;   $0300 "A2LB", $0304 state (1 running, 2 done), $0305 failure count,
;   $0307 tool 1 (ca65), $0308 "M7SPBLK"
;   $0310 slot, $0311/$0312 SmartPort entry, $0313 device count,
;   $0314-$0316 unit 1 block count, $0317 alias verdict (0 = distinct,
;   else aliased bank), $0318 alias partner, $0319 bytes of zero page the
;   SmartPort firmware changed (max over calls), $031A error code of a read
;   one block past the end, $031B RW-call zero-page diff total
;   $0320+k check k verdict (0 pass, 1 fail), $033F number of checks
;   $0340-$0347 zero-page addresses the SmartPort firmware changed in the
;   last call that changed the most ($FF = unused slot)
; Timing marks ($037C): 1/2 copy_to_bank 1 KiB, 3/4 copy_from_bank 1 KiB,
;   5/6 SmartPort READ 512 B, 7/8 SmartPort WRITE 512 B.

        .setcpu "65SC02"
        .include "../spblk.inc"
        .include "../vfsp1.inc"
        .include "../rwmain.inc"

        .import __TSTLC_LOAD__, __TSTLC_RUN__, __TSTLC_SIZE__
        .import __B59IMG_LOAD__, __B59IMG_SIZE__
        .import vfs_call, vfs_p1_install, maux_copy_install, p1_vtab_src
        .import cpi_src, cpi_end, cpo_src, cpo_end

HOME    = $FC58
COUT    = $FDED
CROUT   = $FD8E
PRBYTE  = $FDDA
SETKBD  = $FE89
SETVID  = $FE93

MBOX       = $0300
MBOX_STATE = MBOX+4
MBOX_FAILS = MBOX+5
MBOX_MARK  = MBOX+$7C
M_SLOT   = MBOX+$10
M_ENTRY  = MBOX+$11
M_DEVS   = MBOX+$13
M_BLKS   = MBOX+$14
M_ALIAS  = MBOX+$17
M_APART  = MBOX+$18
M_SPZP   = MBOX+$19
M_BEYOND = MBOX+$1A
M_RWZP   = MBOX+$1B
M_CHECKS = MBOX+$20
M_NCHK   = MBOX+$3F
M_SPZPA  = MBOX+$40
M_IRQSP  = MBOX+$48     ; IRQs serviced during the SmartPort loop (LE16)
M_IRQB   = MBOX+$4A     ; IRQs serviced during copies/stubs (LE16)
M_LMINB  = MBOX+$4C     ; IRQ latency min/max in cycles, copy phase
M_LMAXB  = MBOX+$4E
M_LMINS  = MBOX+$50     ; IRQ latency min/max in cycles, SmartPort phase
M_LMAXS  = MBOX+$52
M_SUB    = MBOX+$54     ; sub-results: varlen, stubs, faults, mbox, SP-IRQ
M_IRQSTB = MBOX+$5A     ; IRQs taken while t_stubs ran (gaps only, LE16)
M_AUXIRQ = MBOX+$5C     ; IRQs that arrived with RAMRD/RAMWRT aux (must be 0)
M_AUXALL = MBOX+$5D     ; same, whole run
M_STKLO  = MBOX+$5E     ; lowest page-1 stack byte touched (low byte)

CLR80STORE = $C000
SET80STORE = $C001
RAMWRTOFF  = $C004
RAMWRTON   = $C005
CLR80VID   = $C00C
RD80STORE  = $C018
RDPAGE2    = $C01C
TXTSET     = $C051
LOWSCR     = $C054
HISCR      = $C055
RWBANK     = $C073
LCRAM_RO   = $C080      ; read LC RAM bank 2, write-protected
LCRAM_RW   = $C083      ; read LC RAM bank 2, write-enable (read twice)
LCROM      = $C082      ; read ROM, write-protected
RAMRDOFF   = $C002
RAMRDON    = $C003
RDRAMRD    = $C013
RDRAMWRT   = $C014
VIA_T1CL   = $C404      ; Mockingboard (slot 4) 6522 #1
VIA_T1CH   = $C405
VIA_ACR    = $C40B
VIA_IER    = $C40E
LAT_SP     = $2FFE      ; T1 period for the SmartPort phase (12,288 cyc)
LAT_CP     = $07CE      ; T1 period for the copy phase (2,000 cyc)

WBUF   = $0800          ; 512 B SmartPort write pattern
RBUF   = $0A00          ; 512 B readback, guard $0C00-$0C0F
RGUARD = $0C00
ZPSNAP = $0D00          ; zero-page snapshot
SAVEB  = $0E00          ; 512 B original block contents
PAT    = $1000          ; 1 KiB bank pattern
RDB    = $1400          ; 1 KiB readback, guard $1800-$180F
DGUARD = $1800
STKSNAP = $1900
STATL  = $1A00          ; SmartPort status list
GPAT   = $1C00          ; 1 KiB guard pattern for aux guard windows
XBUF   = $4400          ; 4 KiB scratch for variable-length copies
RC4 = $04               ; llvm-mos imaginary registers (stub arguments)
RC5 = $05
RC6 = $06
RC7 = $07
SENT_LO = $58           ; sentinel pages $58-$BE
SENT_HI = $BF

        .zeropage
p1:     .res 2
p2:     .res 2
pp:     .res 2

; ------------------------------------------------------------- macros
; Call a trampoline routine in LC RAM (write-protected), counting any
; zero-page change. A carries the routine's input; C/A its result.
.macro RWCALL proc
        jsr zsnap
        jsr proc
        php
        pha
        phx
        jsr zcmp
        clc
        adc rwzp
        sta rwzp
        plx
        pla
        plp
.endmacro

.macro SETW var, value
        lda #<(value)
        sta var
        lda #>(value)
        sta var+1
.endmacro

        .segment "CODE"
start:  sei
        cld
        lda #30
        sta MBOX_MARK
        ldx #$FF                ; we never return to ProDOS: own the stack
        txs
        jsr stk_paint
        tsx
        stx sp0
        sta CLR80VID
        sta CLR80STORE
        sta LOWSCR
        sta TXTSET
        jsr SETVID
        jsr SETKBD
        jsr HOME
        ldx #0
:       lda mbinit,x
        sta MBOX,x
        inx
        cpx #mbinit_len
        bne :-
        lda #0
:       sta MBOX,x
        inx
        cpx #$7C
        bne :-
        stz RWBANK
        stz rw_cur_bank
        stz nchk
        stz rwzp
        stz spzp
        ; snapshot the stack above SP for the end-of-run check
        ldx #0
:       lda $0100,x
        sta STKSNAP,x
        inx
        bne :-
        ; test scaffolding only: the IRQ handler lives in LC RAM bank 2
        bit LCRAM_RW
        bit LCRAM_RW
        lda #<irq_lc            ; LC IRQ vector -> test handler
        sta $FFFE
        lda #>irq_lc
        sta $FFFF
        SETW p1, __TSTLC_LOAD__
        SETW p2, __TSTLC_RUN__
        ldy #0
:       lda (p1),y
        sta (p2),y
        iny
        cpy #<__TSTLC_SIZE__
        bne :-
        bit LCROM
        ; the placement under test: maux page-1 copy primitives + P1 block
        jsr maux_copy_install
        ; load the test Bank-59 handler image at bank 59 $0200
        SETW rw_main, __B59IMG_LOAD__
        SETW rw_aux, BANK59_ENTRY
        SETW cnt, __B59IMG_SIZE__
@ldimg: lda cnt+1
        cmp #4
        bcc :+
        SETW rw_len, 1024
        bra :++
:       lda cnt
        sta rw_len
        lda cnt+1
        sta rw_len+1
:       lda #RW_VFS_BANK
        jsr rw_copy_to_bank
        sec
        lda cnt
        sbc rw_len
        sta cnt
        lda cnt+1
        sbc rw_len+1
        sta cnt+1
        clc
        lda rw_main
        adc rw_len
        sta rw_main
        lda rw_main+1
        adc rw_len+1
        sta rw_main+1
        clc
        lda rw_aux
        adc rw_len
        sta rw_aux
        lda rw_aux+1
        adc rw_len+1
        sta rw_aux+1
        lda cnt
        ora cnt+1
        bne @ldimg
        SETW rw_len, 1024
        jsr vfs_p1_install      ; page-1 code from the Bank-59 image
        jsr sent_fill
        jsr iprint
        .byte "A2-568 NO-LC VFS PLACEMENT (P1+B59)",0
        lda #31
        sta MBOX_MARK
        jsr CROUT

; =================================================== SmartPort checks
        ; ---- SPFIND: slot 7, entry $C7xx
        jsr sp_find
        bcs @f1
        sta M_SLOT
        cmp #7
        bne @f1
        lda sp_entry
        sta M_ENTRY
        lda sp_entry+1
        sta M_ENTRY+1
        cmp #$C7
        bne @f1
        clc
        bra @v1
@f1:    sec
@v1:    jsr verdict
        .byte "SP FIND SLOT 7",0

        ; ---- STATUS unit 0 code 0: device count
        SETW sp_buf, STATL
        lda #0
        ldx #0
        jsr sp_status
        bcs @f2
        lda STATL
        sta M_DEVS
        beq @f2
        clc
        bra @v2
@f2:    sec
@v2:    jsr verdict
        .byte "SP STATUS HOST DEVCOUNT",0

        ; ---- STATUS unit 1 code 0: status byte + 24-bit block count
        lda #1
        ldx #0
        jsr sp_status
        bcs @f3
        lda STATL+1
        sta M_BLKS
        lda STATL+2
        sta M_BLKS+1
        lda STATL+3
        sta M_BLKS+2
        ora M_BLKS+1
        ora M_BLKS
        beq @f3
        clc
        bra @v3
@f3:    sec
@v3:    jsr verdict
        .byte "SP STATUS UNIT1 BLOCKS",0
        jsr iprint
        .byte "SLOT ",0
        lda M_SLOT
        jsr PRBYTE
        jsr iprint
        .byte " ENT ",0
        lda M_ENTRY+1
        jsr PRBYTE
        lda M_ENTRY
        jsr PRBYTE
        jsr iprint
        .byte " DEV ",0
        lda M_DEVS
        jsr PRBYTE
        jsr iprint
        .byte " BLK ",0
        lda M_BLKS+2
        jsr PRBYTE
        lda M_BLKS+1
        jsr PRBYTE
        lda M_BLKS
        jsr PRBYTE
        jsr CROUT

        ; ---- read/modify/readback/restore 4 blocks with 24-bit numbers
        stz bad
        stz bi
        stz tested
@blk:   lda bi
        asl a
        asl a
        tax
        lda blklist,x
        sta sp_blk
        lda blklist+1,x
        sta sp_blk+1
        lda blklist+2,x
        sta sp_blk+2
        jsr blk_below_count     ; skip blocks past the device end
        bcs @nextb
        inc tested
        jsr blk_one
        bcc @nextb
@bblk:  inc bad
@nextb: inc bi
        lda bi
        cmp #4
        bne @blk
        lda tested
        cmp #4
        bne :+
        lda bad
        cmp #1                  ; C=1 if any block failed
        bra :++
:       sec                     ; fewer than 4 blocks exercised
:       jsr verdict
        .byte "SP RW 512B 4 BLOCKS 24-BIT",0

        ; timed raw calls on block 291: read, then write the same bytes
        lda #$23
        sta sp_blk
        lda #$01
        sta sp_blk+1
        stz sp_blk+2
        SETW sp_buf, RBUF
        lda #5
        sta MBOX_MARK
        lda #1
        jsr sp_read_blk512
        ldx #6
        stx MBOX_MARK
        lda #7
        sta MBOX_MARK
        lda #1
        jsr sp_write_blk512
        ldx #8
        stx MBOX_MARK

        ; ---- flags: I=0/D=1 in, same out; I=1 in, I=1 out
        stz bad
        lda #0
        sta sp_blk+2
        lda #$01
        sta sp_blk+1
        lda #$23
        sta sp_blk
        SETW sp_buf, RBUF
        cli
        sed
        lda #1
        jsr sp_read_blk512
        php
        cld
        sei
        pla
        bcs :+
        and #$0C                ; D | I
        cmp #$08                ; D=1, I=0
        beq @fl2
:       inc bad
@fl2:   lda #1
        jsr sp_read_blk512
        php
        pla
        and #$04
        bne :+
        inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "SP I/D FLAGS RESTORED",0

        ; ---- guards: buffer window, RAMWRT state
        stz bad
        SETW sp_buf, $BF00
        lda #1
        jsr sp_read_blk512
        jsr want_spbuf
        SETW sp_buf, $BE01
        lda #1
        jsr sp_read_blk512
        jsr want_spbuf
        SETW sp_buf, $01F0
        lda #1
        jsr sp_read_blk512
        jsr want_spbuf
        SETW sp_buf, RBUF
        sta RAMWRTON
        lda #1
        jsr sp_read_blk512
        sta RAMWRTOFF
        bcc :+
        cmp #SPE_STATE
        beq :++
:       inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "SP GUARDS BUF+STATE",0

        ; ---- informational: one block past the end
        lda M_BLKS
        sta sp_blk
        lda M_BLKS+1
        sta sp_blk+1
        lda M_BLKS+2
        sta sp_blk+2
        SETW sp_buf, RBUF
        lda #1
        jsr sp_read_blk512
        bcs :+
        lda #0
:       sta M_BEYOND
        lda spzp
        sta M_SPZP
        jsr iprint
        .byte "  PAST-END ERR ",0
        lda M_BEYOND
        jsr PRBYTE
        jsr iprint
        .byte " FW ZP CHANGED ",0
        lda M_SPZP
        jsr PRBYTE
        jsr CROUT

; ============================================== RamWorks trampoline
        lda #32
        sta MBOX_MARK
        ; guard windows aux $1C00 and $2400 in banks 58..63, bank 58 $2000
        jsr gen_gpat
        stz bad
        lda #58
        sta bk
@g:     SETW rw_main, GPAT
        SETW rw_aux, $1C00
        lda bk
        RWCALL rw_copy_to_bank
        jsr okc
        SETW rw_aux, $2400
        lda bk
        RWCALL rw_copy_to_bank
        jsr okc
        inc bk
        lda bk
        cmp #64
        bne @g
        SETW rw_aux, $2000
        lda #58
        RWCALL rw_copy_to_bank
        jsr okc
        ; patterns to banks 59..63 at aux $2000
        lda #59
        sta bk
@w:     lda bk
        jsr gen_bankpat
        SETW rw_main, PAT
        SETW rw_aux, $2000
        lda bk
        RWCALL rw_copy_to_bank
        jsr okc
        inc bk
        lda bk
        cmp #64
        bne @w
        ; timed raw calls: PAT still holds bank 63's pattern (rewrite it)
        lda #1
        sta MBOX_MARK
        lda #63
        jsr rw_copy_to_bank
        ldx #2
        stx MBOX_MARK
        SETW rw_main, RDB
        lda #3
        sta MBOX_MARK
        lda #63
        jsr rw_copy_from_bank
        ldx #4
        stx MBOX_MARK
        ; read back 59..63
        stz bad2
        lda #59
        sta bk
@r:     jsr clr_rdb
        SETW rw_main, RDB
        SETW rw_aux, $2000
        lda bk
        RWCALL rw_copy_from_bank
        jsr okc
        lda bk
        jsr gen_bankpat
        SETW p1, RDB
        SETW p2, PAT
        jsr cmp1k
        bcc :+
        inc bad
:       jsr chk_dguard
        bcc :+
        inc bad
:       inc bk
        lda bk
        cmp #64
        bne @r
        ; unaligned windows: main $0813 -> aux $3013 (bank 61) -> RDB
        SETW rw_main, WBUF+$13
        SETW rw_aux, $3013
        lda #61
        RWCALL rw_copy_to_bank
        jsr okc
        jsr clr_rdb
        SETW rw_main, RDB
        lda #61
        RWCALL rw_copy_from_bank
        jsr okc
        SETW p1, RDB
        SETW p2, WBUF+$13
        jsr cmp1k
        bcc :+
        inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW COPY 1K BANKS 59-63 +UNALIGN",0

        ; guards: banks 58..63 $1C00/$2400 and bank 58 $2000 untouched
        lda #58
        sta bk
@gc:    SETW rw_aux, $1C00
        jsr guard_one
        SETW rw_aux, $2400
        jsr guard_one
        inc bk
        lda bk
        cmp #64
        bne @gc
        SETW rw_aux, $2000
        lda #58
        sta bk
        jsr guard_one
        lda bad2
        cmp #1
        jsr verdict
        .byte "RW ADJACENT BANKS/WINDOWS INTACT",0

        ; ---- bank ceiling: 64, 65, 127, 255 refused (to and from)
        stz bad
        SETW rw_main, PAT
        SETW rw_aux, $2000
        ldx #0
@bg:    phx
        lda bankbad,x
        RWCALL rw_copy_to_bank
        jsr want_rwbank
        plx
        phx
        lda bankbad,x
        RWCALL rw_copy_from_bank
        jsr want_rwbank
        plx
        inx
        cpx #4
        bne @bg
        lda bad
        cmp #1
        jsr verdict
        .byte "RW BANK>=64 REFUSED",0

        ; ---- window ranges
        stz bad
        SETW rw_main, PAT
        SETW rw_aux, $BD00
        lda #60
        RWCALL rw_copy_to_bank
        jsr want_rwrange
        SETW rw_aux, $BC01
        lda #60
        RWCALL rw_copy_to_bank
        jsr want_rwrange
        SETW rw_aux, $2000
        SETW rw_main, $01FF
        lda #60
        RWCALL rw_copy_to_bank
        jsr want_rwrange
        SETW rw_main, PAT       ; $BC00 is the last legal start
        SETW rw_aux, $BC00
        lda #60
        RWCALL rw_copy_to_bank
        bcc :+
        inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW RANGE GUARDS",0

        ; ---- state: RAMWRT on at entry is refused, nothing written
        stz bad
        SETW rw_main, PAT
        SETW rw_aux, $2000
        sta RAMWRTON
        lda #60
        jsr rw_copy_to_bank
        sta RAMWRTOFF
        bcc :+
        cmp #RWE_STATE
        beq :++
:       inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW STATE GUARD (RAMWRT)",0

        ; ---- flags: I=0/D=1 restored; I=1 restored
        stz bad
        SETW rw_main, PAT
        SETW rw_aux, $2000
        cli
        sed
        lda #62
        jsr rw_copy_to_bank
        php
        cld
        sei
        pla
        bcs :+
        and #$0C
        cmp #$08
        beq :++
:       inc bad
:       lda #62
        RWCALL rw_copy_from_bank
        php
        pla
        and #$04
        bne :+
        inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW I/D FLAGS RESTORED",0

        ; ---- 80STORE+PAGE2 bracket: aux $0400 of bank 60, screen intact
        stz bad
        jsr scr_sum
        sta ssum
        stx ssum+1
        lda #60
        jsr gen_bankpat
        SETW rw_main, PAT
        SETW rw_aux, $0400
        sta SET80STORE
        sta HISCR               ; memory select: $0400-$07FF -> aux
        lda #60
        RWCALL rw_copy_to_bank
        bcc :+
        inc bad
:       jsr clr_rdb
        SETW rw_main, RDB
        lda #60
        RWCALL rw_copy_from_bank
        bcc :+
        inc bad
:       lda RD80STORE           ; both still on?
        and RDPAGE2
        bmi :+
        inc bad
:       sta LOWSCR
        sta CLR80STORE
        SETW p1, RDB
        SETW p2, PAT
        jsr cmp1k
        bcc :+
        inc bad
:       jsr scr_sum
        cmp ssum
        bne :+
        cpx ssum+1
        beq :++
:       inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW 80STORE/PAGE2 BRACKET",0

        ; ---- alias self-test over the VFS carve 59..63
        lda #33
        sta MBOX_MARK
        lda #59
        sta rw_lo
        lda #63
        sta rw_hi
        RWCALL rw_alias_check
        bcc @aok
        sta M_ALIAS
        stx M_APART
        sec
        bra @av
@aok:   stz M_ALIAS
        stz M_APART
        clc
@av:    jsr verdict
        .byte "RW ALIAS 59-63 DISTINCT",0
        lda M_ALIAS
        beq @noal
        jsr iprint
        .byte "  ALIAS BANK ",0
        lda M_ALIAS
        jsr PRBYTE
        jsr iprint
        .byte " = ",0
        lda M_APART
        jsr PRBYTE
        jsr CROUT

        ; ---- page 1 still holds exactly the maux templates + P1 block
@noal:  jsr p1_check
        jsr verdict
        .byte "PAGE-1 BLOCK INTACT (NO LC)",0

; ================================ interrupt-load sections (A2-559)
; LC bank 2 stays read-enabled (write-protected) for these sections, so
; the 6502 IRQ vector comes from LC $FFFE (irq_lc) and no ROM routine
; is called until LCROM. The Mockingboard 6522 T1 runs free and every
; interrupt records its latency (T1 latch - counter at handler entry).
        stz sub_sp
        stz sub_var
        stz sub_stub
        stz sub_flt
        stz sub_mb
        stz sub_up
        bit LCRAM_RO
        ; ---- phase A: SmartPort read/modify/restore loop, IRQs on
        lda #34
        sta MBOX_MARK
        lda #<LAT_SP
        ldx #>LAT_SP
        jsr irq_start
        cli                     ; SmartPort calls run with IRQs enabled
        lda #8
        sta iter
@irqa:  ldx #0                  ; block 291
        jsr setblk
        jsr blk_one
        bcc :+
        inc sub_sp
:       ldx #4                  ; block 33023
        jsr setblk
        jsr blk_one
        bcc :+
        inc sub_sp
:       dec iter
        bne @irqa
        jsr irq_stop
        lda icnt
        sta M_IRQSP
        lda icnt+1
        sta M_IRQSP+1
        lda lmin
        sta M_LMINS
        lda lmin+1
        sta M_LMINS+1
        lda lmax
        sta M_LMAXS
        lda lmax+1
        sta M_LMAXS+1
        ; ---- phase B: copies and stubs, IRQs on
        lda #36
        sta MBOX_MARK
        lda #<LAT_CP
        ldx #>LAT_CP
        jsr irq_start
        jsr t_varlen
        lda #37
        sta MBOX_MARK
        lda icnt
        sta istub
        lda icnt+1
        sta istub+1
        jsr t_down
        lda #39
        sta MBOX_MARK
        jsr t_up
        lda #40
        sta MBOX_MARK
        sec                     ; interrupts taken during the downcalls
        lda icnt
        sbc istub
        sta M_IRQSTB
        lda icnt+1
        sbc istub+1
        sta M_IRQSTB+1
        lda auxirq
        sta M_AUXIRQ
        jsr t_dfault
        lda #41
        sta MBOX_MARK
        jsr t_mbox
        lda #42
        sta MBOX_MARK
        cli                     ; serve any interrupt left pending by the
        nop                     ; masked test code above, so it is not
        nop                     ; charged to the measurement
        sei
        jsr lat_reset           ; latency: only the load loop below,
        cli                     ; where nothing but the copies mask
        lda #16
        sta iter
@irqb:  SETW rw_main, PAT
        SETW rw_aux, $2000
        SETW rw_len, 1024
        lda #61
        jsr rw_copy_to_bank
        SETW rw_main, XBUF
        lda #61
        jsr rw_copy_from_bank
        SETW dc_a, PAT
        SETW dc_b, XBUF+$800
        SETW dc_len, 512
        lda #6                  ; COPYR: stubs in and out, no processing
        jsr dcall
        dec iter
        bne @irqb
        jsr irq_stop
        lda #43
        sta MBOX_MARK
        lda icnt
        sta M_IRQB
        lda icnt+1
        sta M_IRQB+1
        lda lmin
        sta M_LMINB
        lda lmin+1
        sta M_LMINB+1
        lda lmax
        sta M_LMAXB
        lda lmax+1
        sta M_LMAXB+1
        SETW rw_len, 1024
        bit LCROM
        lda sub_var
        sta M_SUB
        lda sub_stub
        sta M_SUB+1
        lda sub_flt
        sta M_SUB+2
        lda sub_mb
        sta M_SUB+3
        lda sub_sp
        sta M_SUB+4
        lda sub_up
        sta M_SUB+5
        lda auxirq
        sta M_AUXALL
        jsr stk_scan

        ; verdicts for the interrupt-load sections
        lda M_IRQSP
        ora M_IRQSP+1
        beq @va1                ; no interrupt was taken: not a test
        lda sub_sp
        cmp #1
        bra @va2
@va1:   sec
@va2:   jsr verdict
        .byte "SP LOOP WITH IRQS ON",0
        lda sub_var
        cmp #1
        jsr verdict
        .byte "VARLEN COPY 1..1024 + GUARDS",0
        lda M_IRQSTB            ; gaps must have taken interrupts and
        ora M_IRQSTB+1          ; none may arrive under an aux mapping
        beq @vs1
        lda M_AUXALL
        bne @vs1
        lda sub_stub
        cmp #1
        bra @vs2
@vs1:   sec
@vs2:   jsr verdict
        .byte "DOWNCALL + B59 STUBS (IRQ GAPS)",0
        lda sub_flt
        cmp #1
        jsr verdict
        .byte "B59 STUB FAULTS + LEN 0",0
        lda sub_mb
        cmp #1
        jsr verdict
        .byte "MBOX ROUND TRIP $BF10",0
        lda sub_up
        cmp #1
        jsr verdict
        .byte "SP UPCALL FROM BANK 59",0
        lda M_STKLO             ; never at or below the floor $0180
        cmp #$80
        bcc @stk1
        beq @stk1               ; (the first painted byte touched: suspect)
        clc
        bra @stk2
@stk1:  sec
@stk2:  jsr verdict
        .byte "STACK STAYS ABOVE FLOOR $0180",0
        ; window = max - min latency in the copy phase, must be < 1040
        sec
        lda M_LMAXB
        sbc M_LMINB
        sta tel
        lda M_LMAXB+1
        sbc M_LMINB+1
        sta tel+1
        lda M_IRQB
        ora M_IRQB+1
        beq @vw1
        lda tel+1
        cmp #>1040
        bcc @vw0
        bne @vw1
        lda tel
        cmp #<1040
        bcs @vw1
@vw0:   clc
        bra @vw2
@vw1:   sec
@vw2:   jsr verdict
        .byte "MASKED WINDOW < 1040 CYCLES",0
        jsr iprint
        .byte "  IRQ SP ",0
        lda M_IRQSP+1
        jsr PRBYTE
        lda M_IRQSP
        jsr PRBYTE
        jsr iprint
        .byte " CP ",0
        lda M_IRQB+1
        jsr PRBYTE
        lda M_IRQB
        jsr PRBYTE
        jsr iprint
        .byte " WIN ",0
        lda tel+1
        jsr PRBYTE
        lda tel
        jsr PRBYTE
        jsr CROUT
        ; ---- zero page across every RW call, stack above sp0
        lda rwzp
        sta M_RWZP
        stz bad
        lda rwzp
        beq :+
        inc bad
:       ldx sp0
:       inx
        beq :+
        lda $0100,x
        cmp STKSNAP,x
        beq :-
        inc bad
:       lda bad
        cmp #1
        jsr verdict
        .byte "RW ZP + STACK INTACT",0

        ; ---- main sentinel $4000-$BEFF
        jsr sent_check
        jsr verdict
        .byte "MAIN RAM SENTINEL $5800-$BEFF",0

        lda nchk
        sta M_NCHK
        lda #2
        sta MBOX_STATE
        jsr iprint
        .byte "DONE FAILS ",0
        lda MBOX_FAILS
        jsr PRBYTE
        jsr CROUT
hang:   bra hang

; ================================================= helpers
; one block: save, write pattern, read back, restore, read back. C=1 bad
blk_one:
        SETW sp_buf, SAVEB      ; 1. save original
        jsr sp_read_z
        bcs @x
        jsr gen_blkpat          ; 2. write pattern
        SETW sp_buf, WBUF
        jsr sp_write_z
        bcs @x
        jsr clr_rbuf            ; 3. read back into a cleared buffer
        SETW sp_buf, RBUF
        jsr sp_read_z
        bcs @x
        SETW p1, RBUF
        SETW p2, WBUF
        jsr cmp512
        bcs @x
        jsr chk_rguard
        bcs @x
        SETW sp_buf, SAVEB      ; 4. restore original, read back again
        jsr sp_write_z
        bcs @x
        jsr clr_rbuf
        SETW sp_buf, RBUF
        jsr sp_read_z
        bcs @x
        SETW p1, RBUF
        SETW p2, SAVEB
        jsr cmp512
@x:     rts

; SmartPort read/write on unit 1, recording zero-page changes made by the
; firmware (max over calls in spzp). C/A = driver result.
sp_read_z:
        jsr zsnap
        lda #1
        jsr sp_read_blk512
        bra spz
sp_write_z:
        jsr zsnap
        lda #1
        jsr sp_write_blk512
spz:    php
        pha
        jsr zcmp
        cmp spzp
        bcc @x
        sta spzp
        ldy #7                  ; record which bytes (first 8)
        lda #$FF
:       sta M_SPZPA,y
        dey
        bpl :-
        ldy #0
        ldx #0
:       lda $00,x
        cmp ZPSNAP,x
        beq :+
        txa
        sta M_SPZPA,y
        iny
        cpy #8
        beq @x
:       inx
        bne :--
@x:     pla
        plp
        rts

; zsnap: copy zero page to ZPSNAP (preserves A, P).
zsnap:  php
        pha
        ldx #0
:       lda $00,x
        sta ZPSNAP,x
        inx
        bne :-
        pla
        plp
        rts
; zcmp: A = number of zero-page bytes differing from ZPSNAP.
zcmp:   ldy #0
        ldx #0
:       lda $00,x
        cmp ZPSNAP,x
        beq :+
        iny
:       inx
        bne :--
        tya
        rts

; C=0 if sp_blk < unit-1 block count (24-bit compare)
blk_below_count:
        lda sp_blk
        cmp M_BLKS
        lda sp_blk+1
        sbc M_BLKS+1
        lda sp_blk+2
        sbc M_BLKS+2
        rts                     ; C=1 if blk >= count

; WBUF[i] = i EOR key, key = blk_lo*5 + blk_mid*$33 + half*$47 + $C3
gen_blkpat:
        lda sp_blk
        asl a
        asl a
        clc
        adc sp_blk
        sta key
        lda sp_blk+1
        ldx #$33
        jsr mul8
        clc
        adc key
        adc #$C3
        sta key
        ldy #0
:       tya
        eor key
        sta WBUF,y
        tya
        eor key
        eor #$47
        sta WBUF+$100,y
        iny
        bne :-
        rts

; PAT[p*256+y] = y EOR (b*$71 + p*$3B), b in A
gen_bankpat:
        ldx #$71
        jsr mul8
        sta key
        SETW p1, PAT
        ldx #4
@pg:    ldy #0
:       tya
        eor key
        sta (p1),y
        iny
        bne :-
        lda key
        clc
        adc #$3B
        sta key
        inc p1+1
        dex
        bne @pg
        rts

gen_gpat:
        SETW p1, GPAT
        ldx #4
@pg:    ldy #0
:       tya
        eor #$5A
        eor p1+1
        sta (p1),y
        iny
        bne :-
        inc p1+1
        dex
        bne @pg
        rts

; A = A * X (mod 256)
mul8:   sta mtmp
        lda #0
        cpx #0
        beq @x
:       clc
        adc mtmp
        dex
        bne :-
@x:     rts

clr_rbuf:
        ldy #0
        lda #$EE
:       sta RBUF,y
        sta RBUF+$100,y
        iny
        bne :-
        lda #$C9
        ldy #15
:       sta RGUARD,y
        dey
        bpl :-
        rts
chk_rguard:
        ldy #15
:       lda RGUARD,y
        cmp #$C9
        bne @bad
        dey
        bpl :-
        clc
        rts
@bad:   sec
        rts

clr_rdb:
        SETW p1, RDB
        ldx #4
        lda #$EE
@pg:    ldy #0
:       sta (p1),y
        iny
        bne :-
        inc p1+1
        dex
        bne @pg
        lda #$D7
        ldy #15
:       sta DGUARD,y
        dey
        bpl :-
        rts
chk_dguard:
        ldy #15
:       lda DGUARD,y
        cmp #$D7
        bne @bad
        dey
        bpl :-
        clc
        rts
@bad:   sec
        rts

; C=1 if the 512/1024 bytes at (p1) and (p2) differ
cmp512: ldx #2
        bra cmpn
cmp1k:  ldx #4
cmpn:   ldy #0
:       lda (p1),y
        cmp (p2),y
        bne @bad
        iny
        bne :-
        inc p1+1
        inc p2+1
        dex
        bne :-
        clc
        rts
@bad:   sec
        rts

; read 1 KiB from bank bk at rw_aux into RDB; bad2++ unless it is GPAT
guard_one:
        jsr clr_rdb
        SETW rw_main, RDB
        lda bk
        RWCALL rw_copy_from_bank
        bcs @bad
        SETW p1, RDB
        SETW p2, GPAT
        jsr cmp1k
        bcc @ok
@bad:   inc bad2
@ok:    rts

okc:    bcc :+
        inc bad
:       rts
want_spbuf:
        bcc :+
        cmp #SPE_BUF
        beq :++
:       inc bad
:       rts
want_rwbank:
        bcc :+
        cmp #RWE_BANK
        beq :++
:       inc bad
:       rts
want_rwrange:
        bcc :+
        cmp #RWE_RANGE
        beq :++
:       inc bad
:       rts

; 16-bit additive checksum of main text page $0400-$07FF -> A/X
scr_sum:
        SETW p1, $0400
        stz ssum2
        stz ssum2+1
        ldx #4
@pg:    ldy #0
:       lda (p1),y
        clc
        adc ssum2
        sta ssum2
        bcc :+
        inc ssum2+1
:       iny
        bne :--
        inc p1+1
        dex
        bne @pg
        lda ssum2
        ldx ssum2+1
        rts

; sentinel: byte at $hhll = ll EOR hh EOR $3C
sent_fill:
        lda #SENT_LO
        sta p1+1
        stz p1
@pg:    ldy #0
:       tya
        eor p1+1
        eor #$3C
        sta (p1),y
        iny
        bne :-
        inc p1+1
        lda p1+1
        cmp #SENT_HI
        bne @pg
        rts
sent_check:
        lda #SENT_LO
        sta p1+1
        stz p1
@pg:    ldy #0
:       tya
        eor p1+1
        eor #$3C
        cmp (p1),y
        bne @bad
        iny
        bne :-
        inc p1+1
        lda p1+1
        cmp #SENT_HI
        bne @pg
        clc
        rts
@bad:   sec
        rts

; verdict: C=1 fail. Prints "PASS name"/"FAIL name" + CR (name inline
; after the JSR), records the result at M_CHECKS+k and counts failures.
verdict:
        lda #0
        rol a
        sta vflag
        ldx nchk
        sta M_CHECKS,x
        inc nchk
        lda vflag
        beq @pass
        inc MBOX_FAILS
        jsr iprint
        .byte "FAIL ",0
        bra @name
@pass:  jsr iprint
        .byte "PASS ",0
@name:  pla
        sta pp
        pla
        sta pp+1
        jsr putpp
        jsr CROUT
        bra retpp

; iprint: print the zero-terminated string inline after the JSR.
iprint: pla
        sta pp
        pla
        sta pp+1
        jsr putpp
retpp:  lda pp+1
        pha
        lda pp
        pha
        rts
; putpp: print from pp+1 up to the zero byte; leaves pp at the zero.
putpp:  inc pp
        bne :+
        inc pp+1
:       lda (pp)
        beq :+
        ora #$80
        jsr COUT
        bra putpp
:       rts

; ---------------------------------------------- A2-559 test helpers
; X = offset into blklist -> sp_blk
setblk: lda blklist,x
        sta sp_blk
        lda blklist+1,x
        sta sp_blk+1
        lda blklist+2,x
        sta sp_blk+2
        rts

; Start 6522 T1 free-running with latch A/X; counters reset. Leaves I=1.
irq_start:
        sei
        sta latch
        stx latch+1
        stz icnt
        stz icnt+1
        jsr lat_reset
        lda #$40
        sta VIA_ACR             ; T1 continuous, PB7 off
        lda #$7F
        sta VIA_IER             ; every VIA interrupt off
        lda latch
        sta VIA_T1CL            ; latch low
        lda latch+1
        sta VIA_T1CH            ; latch high: load counter, start, clear flag
        lda #$C0
        sta VIA_IER             ; enable the T1 interrupt
        rts
lat_reset:
        lda #$FF
        sta lmin
        sta lmin+1
        stz lmax
        stz lmax+1
        rts
irq_stop:
        sei
        lda #$7F
        sta VIA_IER
        lda VIA_T1CL            ; drop a pending flag
        rts

; Called by irq_lc with the Main mapping forced, X:A = T1 counter.
; Records latency = latch - counter (cycles since the T1 time-out).
irq_work:
        sta tcnt
        stx tcnt+1
        sec
        lda latch
        sbc tcnt
        sta tel
        lda latch+1
        sbc tcnt+1
        sta tel+1
        inc icnt
        bne :+
        inc icnt+1
:       lda tel+1
        cmp lmax+1
        bcc @nomax
        bne @max
        lda tel
        cmp lmax
        bcc @nomax
@max:   lda tel
        sta lmax
        lda tel+1
        sta lmax+1
@nomax: lda tel+1
        cmp lmin+1
        bcc @min
        bne @nomin
        lda tel
        cmp lmin
        bcs @nomin
@min:   lda tel
        sta lmin
        lda tel+1
        sta lmin+1
@nomin: rts

; C=1 if cnt bytes at (p1) and (p2) differ (cnt may be 0)
cmpc:   lda cnt
        ora cnt+1
        beq @ok
@lp:    lda (p1)
        cmp (p2)
        bne @bad
        inc p1
        bne :+
        inc p1+1
:       inc p2
        bne :+
        inc p2+1
:       lda cnt
        bne :+
        dec cnt+1
:       dec cnt
        lda cnt
        ora cnt+1
        bne @lp
@ok:    clc
        rts
@bad:   sec
        rts

; fill cnt bytes at (p1) with A
fillc:  sta fillv
@lp:    lda cnt
        ora cnt+1
        beq @x
        lda fillv
        sta (p1)
        inc p1
        bne :+
        inc p1+1
:       lda cnt
        bne :+
        dec cnt+1
:       dec cnt
        bra @lp
@x:     rts

; result counters: C=1 counts a failure
okv:    bcc :+
        inc sub_var
:       rts
okm:    bcc :+
        inc sub_mb
:       rts
oks:    bcc :+
        inc sub_stub
:       rts
; stub result A:X must be 0 (sub_stub) / must be non-zero (sub_flt)
okz:    stx tmp
        ora tmp
        beq :+
        inc sub_stub
:       rts
okz_f:  stx tmp
        ora tmp
        beq :+
        inc sub_flt
:       rts
wantf:  stx tmp
        ora tmp
        bne :+
        inc sub_flt
:       rts

; set the stub arguments: rc4:rc5 = b59 pointer (A/X), rc6:rc7 = len
; from curlen
b59arg: sta RC4
        stx RC5
        lda curlen
        sta RC6
        lda curlen+1
        sta RC7
        rts

; ---- variable-length trampoline copies (bank 60), lengths in lens
t_varlen:
        SETW rw_main, GPAT      ; guard pattern over aux $1C00-$27FF
        SETW rw_len, 1024
        SETW rw_aux, $1C00
        lda #60
        jsr rw_copy_to_bank
        jsr okv
        SETW rw_aux, $2000
        lda #60
        jsr rw_copy_to_bank
        jsr okv
        SETW rw_aux, $2400
        lda #60
        jsr rw_copy_to_bank
        jsr okv
        stz li
@len:   ldx li
        lda lens,x
        sta curlen
        sta rw_len
        lda lens+1,x
        sta curlen+1
        sta rw_len+1
        ; Main PAT -> bank 60 aux $2003 (unaligned, crosses pages)
        SETW rw_main, PAT
        SETW rw_aux, $2003
        lda #60
        jsr rw_copy_to_bank
        jsr okv
        ; read aux $1C00-$27FF back into XBUF..XBUF+$BFF
        SETW rw_len, 1024
        SETW rw_main, XBUF
        SETW rw_aux, $1C00
        lda #60
        jsr rw_copy_from_bank
        jsr okv
        SETW rw_main, XBUF+$400
        SETW rw_aux, $2000
        lda #60
        jsr rw_copy_from_bank
        jsr okv
        SETW rw_main, XBUF+$800
        SETW rw_aux, $2400
        lda #60
        jsr rw_copy_from_bank
        jsr okv
        ; $1C00 block and the 3 bytes before the window: guard pattern
        SETW p1, XBUF
        SETW p2, GPAT
        SETW cnt, $400
        jsr cmpc
        jsr okv
        SETW p1, XBUF+$400
        SETW p2, GPAT
        SETW cnt, 3
        jsr cmpc
        jsr okv
        ; the window: PAT[0..L)
        SETW p1, XBUF+$403
        SETW p2, PAT
        lda curlen
        sta cnt
        lda curlen+1
        sta cnt+1
        jsr cmpc
        jsr okv
        ; tail of the $2000 block when L < $3FD: GPAT[3+L..$400)
        lda curlen+1
        cmp #>$3FD
        bcc @ta
        bne @tb
        lda curlen
        cmp #<$3FD
        bcs @tb
@ta:    clc
        lda #<(XBUF+$403)
        adc curlen
        sta p1
        lda #>(XBUF+$403)
        adc curlen+1
        sta p1+1
        clc
        lda #<(GPAT+3)
        adc curlen
        sta p2
        lda #>(GPAT+3)
        adc curlen+1
        sta p2+1
        sec
        lda #<$3FD
        sbc curlen
        sta cnt
        lda #>$3FD
        sbc curlen+1
        sta cnt+1
        jsr cmpc
        jsr okv
        stz kk
        stz kk+1
        bra @tc
@tb:    sec                     ; window spills into $2400: kk = L - $3FD
        lda curlen
        sbc #<$3FD
        sta kk
        lda curlen+1
        sbc #>$3FD
        sta kk+1
@tc:    clc                     ; $2400 block from kk: GPAT[kk..$400)
        lda #<(XBUF+$800)
        adc kk
        sta p1
        lda #>(XBUF+$800)
        adc kk+1
        sta p1+1
        clc
        lda #<GPAT
        adc kk
        sta p2
        lda #>GPAT
        adc kk+1
        sta p2+1
        sec
        lda #<$400
        sbc kk
        sta cnt
        lda #>$400
        sbc kk+1
        sta cnt+1
        jsr cmpc
        jsr okv
        ; copy_from of L bytes to XBUF+$C07 inside an $EE-filled field
        SETW p1, XBUF+$C00
        SETW cnt, $420
        lda #$EE
        jsr fillc
        lda curlen
        sta rw_len
        lda curlen+1
        sta rw_len+1
        SETW rw_main, XBUF+$C07
        SETW rw_aux, $2003
        lda #60
        jsr rw_copy_from_bank
        jsr okv
        SETW p1, XBUF+$C07
        SETW p2, PAT
        lda curlen
        sta cnt
        lda curlen+1
        sta cnt+1
        jsr cmpc
        jsr okv
        lda XBUF+$C06           ; byte before
        cmp #$EE
        beq :+
        inc sub_var
:       clc                     ; 16 bytes after must still be $EE
        lda #<(XBUF+$C07)
        adc curlen
        sta p1
        lda #>(XBUF+$C07)
        adc curlen+1
        sta p1+1
        ldy #15
:       lda (p1),y
        cmp #$EE
        beq :+
        inc sub_var
:       dey
        bpl :--
        inc li
        inc li
        lda li
        cmp #12
        beq :+
        jmp @len
:       SETW rw_len, 1024
        rts

; ---- A2-568 downcall helpers --------------------------------------
; Fill the Main mailbox ($BF10-$BF1F): A = op; dc_a, dc_b, dc_len, dc_blk
; already set. Calls vfs_call; leaves the reply in $BF10-$BF1F.
dcall:  ldx #15
:       stz RW_MBOX,x
        dex
        bpl :-
        sta RW_MBOX
        lda dc_a
        sta RW_MBOX+2
        lda dc_a+1
        sta RW_MBOX+3
        lda dc_b
        sta RW_MBOX+4
        lda dc_b+1
        sta RW_MBOX+5
        lda dc_len
        sta RW_MBOX+6
        lda dc_len+1
        sta RW_MBOX+7
        lda dc_blk
        sta RW_MBOX+8
        lda dc_blk+1
        sta RW_MBOX+9
        lda dc_blk+2
        sta RW_MBOX+10
        jsr vfs_call
        bcc :+
        inc sub_stub            ; refused
:       lda RW_MBOX+11          ; the entry's own mailbox copy-in result
        beq :+
        inc sub_stub
:       rts

; ---- downcalls: PING, COPYX at several lengths (stubs both ways)
t_down: lda #5
        jsr dcall
        lda #38
        sta MBOX_MARK
        lda RW_MBOX+1
        cmp #$5A
        beq :+
        inc sub_stub
:       stz li
@len:   ldx li
        lda slens,x
        sta dc_len
        sta curlen
        lda slens+1,x
        sta dc_len+1
        sta curlen+1
        SETW p1, XBUF+$400      ; $EE field around the destination
        SETW cnt, $220
        lda #$EE
        jsr fillc
        SETW dc_a, PAT+3
        SETW dc_b, XBUF+$405
        lda #1                  ; COPYX: in, invert in Bank 59, out
        jsr dcall
        lda RW_MBOX+1
        beq :+
        inc sub_stub
:       SETW p1, XBUF+$405      ; destination = ~PAT[3..3+L)
        SETW p2, PAT+3
        lda curlen
        sta cnt
        lda curlen+1
        sta cnt+1
        jsr cmpinv
        bcc :+
        inc sub_stub
:       ldx #4                  ; 5 bytes before untouched
:       lda XBUF+$400,x
        cmp #$EE
        beq :+
        inc sub_stub
:       dex
        bpl :--
        clc                     ; 16 bytes after untouched
        lda #<(XBUF+$405)
        adc curlen
        sta p1
        lda #>(XBUF+$405)
        adc curlen+1
        sta p1+1
        ldy #15
:       lda (p1),y
        cmp #$EE
        beq :+
        inc sub_stub
:       dey
        bpl :--
        inc li
        inc li
        lda li
        cmp #8
        beq :+
        jmp @len
:       rts

; C=1 if any of cnt bytes at (p1) differs from the complement of (p2)
cmpinv: lda cnt
        ora cnt+1
        beq @ok
@lp:    lda (p2)
        eor #$FF
        cmp (p1)
        bne @bad
        inc p1
        bne :+
        inc p1+1
:       inc p2
        bne :+
        inc p2+1
:       lda cnt
        bne :+
        dec cnt+1
:       dec cnt
        lda cnt
        ora cnt+1
        bne @lp
@ok:    clc
        rts
@bad:   sec
        rts

; ---- SmartPort upcalls from Bank 59 against direct Main calls
t_up:   ; READ: block 291 via the Bank-59 upcall vs a direct read
        SETW dc_blk, $0123
        stz dc_blk+2
        SETW dc_b, XBUF
        lda #2
        jsr dcall
        lda RW_MBOX+1
        beq :+
        inc sub_up
:       lda #$23
        sta sp_blk
        lda #$01
        sta sp_blk+1
        stz sp_blk+2
        SETW sp_buf, RBUF
        lda #1
        jsr sp_read_blk512
        bcc :+
        inc sub_up
:       SETW p1, XBUF
        SETW p2, RBUF
        SETW cnt, 512
        jsr cmpc
        bcc :+
        inc sub_up
:       ; WRITE: block 33023 = pattern via the upcall, read back directly,
        ; then restore the original directly
        lda #$FF
        sta sp_blk
        lda #$80
        sta sp_blk+1
        stz sp_blk+2
        SETW sp_buf, SAVEB
        lda #1
        jsr sp_read_blk512
        bcc :+
        inc sub_up
:       jsr gen_blkpat          ; WBUF = pattern for block $0080FF
        SETW dc_a, WBUF
        SETW dc_blk, $80FF
        stz dc_blk+2
        lda #3
        jsr dcall
        lda RW_MBOX+1
        beq :+
        inc sub_up
:       jsr clr_rbuf
        lda #$FF
        sta sp_blk
        lda #$80
        sta sp_blk+1
        stz sp_blk+2
        SETW sp_buf, RBUF
        lda #1
        jsr sp_read_blk512
        bcc :+
        inc sub_up
:       SETW p1, RBUF
        SETW p2, WBUF
        SETW cnt, 512
        jsr cmpc
        bcc :+
        inc sub_up
:       SETW sp_buf, SAVEB      ; restore
        lda #1
        jsr sp_write_blk512
        bcc :+
        inc sub_up
:       rts

; ---- Bank-59 fault table (op 4)
t_dfault:
        lda #4
        jsr dcall
        lda RW_MBOX+1
        beq :+
        sta sub_flt
:       rts

; ---- Main-side mailbox copies (rw_mbox_in/out, Bank 59 $B7F0)
t_mbox: ldx #17                 ; save $BF0F-$BF20
:       lda $BF0F,x
        sta msave,x
        dex
        bpl :-
        ldx #15
:       lda mpat,x
        sta $BF10,x
        dex
        bpl :-
        jsr rw_mbox_in
        jsr okm
        SETW rw_main, XBUF
        SETW rw_aux, BANK59_MBOX
        SETW rw_len, 16
        lda #RW_VFS_BANK
        jsr rw_copy_from_bank
        jsr okm
        SETW p1, XBUF
        SETW p2, mpat
        SETW cnt, 16
        jsr cmpc
        jsr okm
        SETW rw_main, mpat2
        lda #RW_VFS_BANK
        jsr rw_copy_to_bank
        jsr okm
        ldx #15
:       stz $BF10,x
        dex
        bpl :-
        jsr rw_mbox_out
        jsr okm
        SETW p1, $BF10
        SETW p2, mpat2
        SETW cnt, 16
        jsr cmpc
        jsr okm
        lda $BF0F
        cmp msave
        beq :+
        inc sub_mb
:       lda $BF20
        cmp msave+17
        beq :+
        inc sub_mb
:       ldx #17
:       lda msave,x
        sta $BF0F,x
        dex
        bpl :-
        SETW rw_len, 1024
        rts

; ---- page-1 integrity: COPYIN at $0100, P1 vector table and code
p1_check:
        stz bad
        ldx #<(cpi_end - cpi_src - 1)
:       lda cpi_src,x
        cmp COPYIN_ENTRY,x
        beq :+
        inc bad
:       dex
        bpl :--
        ldx #7
:       lda p1_vtab_src,x
        cmp P1_VTAB,x
        beq :+
        inc bad
:       dex
        bpl :--
        ldx #P1_CODE_LEN - 1
:       lda p1code_ref,x
        cmp P1_CODE,x
        beq :+
        inc bad
:       dex
        bpl :--
        lda bad
        cmp #1
        rts

; ---- stack high-water mark: lowest painted byte overwritten
STK_PAINT = $5C
stk_paint:
        ldx #$80
:       lda #STK_PAINT
        sta $0100,x
        inx
        cpx #$F0
        bne :-
        rts
stk_scan:
        ldx #$80
:       lda $0100,x
        cmp #STK_PAINT
        bne :+
        inx
        cpx #$F0
        bne :-
:       stx M_STKLO             ; lowest stack byte the run touched
        rts

; ------------------------------------------- LC-resident test code
        .segment "TSTLC"
; IRQ handler (vector at LC $FFFE). Survives any RAMRD/RAMWRT state,
; counts interrupts that arrive with an aux mapping (auxirq), and
; records latency through irq_work.
irq_lc: pha
        phx
        phy
        lda #0
        bit RDRAMRD
        bpl :+
        sta RAMRDOFF
        ora #$80
:       bit RDRAMWRT
        bpl :+
        sta RAMWRTOFF
        ora #$40
:       pha
        cmp #0
        beq :+
        inc auxirq              ; an aux-mapped interrupt: maux would die
:       lda VIA_T1CL            ; clears the T1 flag
        ldx VIA_T1CH
        cmp #4                  ; low byte wrapped between the two reads
        bcs :+
        inx
:       jsr irq_work
        pla
        asl a
        bcc :+
        sta RAMRDON
:       asl a
        bcc :+
        sta RAMWRTON
:       ply
        plx
        pla
        rti


        .segment "RODATA"
mbinit: .byte "A2LB", 1, 0, 0, 1, "M7SPBLK"
mbinit_len = * - mbinit
; 24-bit test blocks (lo, mid, hi, pad): non-zero mid bytes, far from the
; ProDOS directory/bitmap at the start of the volume
blklist:
        .byte $23, $01, $00, 0  ; 291
        .byte $FF, $80, $00, 0  ; 33023
        .byte $C3, $A5, $00, 0  ; 42435
        .byte $FE, $FF, $00, 0  ; 65534
bankbad:
        .byte 64, 65, 127, 255
lens:   .word 1, 16, 255, 256, 513, 1024
slens:  .word 1, 16, 257, 512
p1code_ref:
        .incbin "p1code.bin"    ; what page 1 must hold at $0148
mpat:   .byte $A5,$B4,$87,$96,$E1,$F0,$C3,$D2,$2D,$3C,$0F,$1E,$69,$78,$4B,$5A
mpat2:  .byte $11,$22,$33,$44,$55,$66,$77,$88,$99,$AA,$BB,$CC,$DD,$EE,$F0,$0F

        .segment "DATA"
sp0:    .byte 0
nchk:   .byte 0
vflag:  .byte 0
bad:    .byte 0
bad2:   .byte 0
bi:     .byte 0
bk:     .byte 0
key:    .byte 0
mtmp:   .byte 0
rwzp:   .byte 0
spzp:   .byte 0
ssum:   .word 0
ssum2:  .word 0
cnt:    .word 0
tested: .byte 0
iter:   .byte 0
li:     .byte 0
curlen: .word 0
kk:     .word 0
latch:  .word 0
icnt:   .word 0
lmin:   .word 0
lmax:   .word 0
tcnt:   .word 0
tel:    .word 0
auxirq: .byte 0
istub:  .word 0
dc_a:   .word 0
dc_b:   .word 0
dc_len: .word 0
dc_blk: .res 3
sub_up: .byte 0
sub_sp: .byte 0
sub_var: .byte 0
sub_stub: .byte 0
sub_flt: .byte 0
sub_mb: .byte 0
fillv:  .byte 0
tmp:    .byte 0
msave:  .res 18
