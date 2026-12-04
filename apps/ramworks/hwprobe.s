; HWPROBE -- Pure NMOS 6502 non-destructive Apple IIe pre-flight hardware probe.
;
; Runs safely on BOTH stock unenhanced NMOS 6502 Apple IIe (128 KiB) and
; enhanced 65C02 Apple IIe (with or without RAMWorks / peripherals).
; Strictly avoids all 65C02 opcodes and performs ZERO writes to peripheral
; slot I/O registers ($C090-$C0FF).
;
; Safety guarantees (A2-006/A2-007/A2-011):
;   - Saves and restores its entire .zeropage footprint ($06-$1B, 22 bytes,
;     including caller user ZP $06-$09 and the Applesoft USR vector $0A-$0C)
;     into BSS before touching any ZP variable and before returning via RTS
;     or MLI QUIT.
;   - Saves RDHIRES ($C01D), RD80STORE ($C018), RDPAGE2 ($C01C) before touching
;     80STORE/PAGE2 and forces LORES ($C056) BEFORE SET80STORE+HISCR so
;     $2000-$3FFF (where hwprobe executes) never maps to aux RAM when HIRES
;     was active at entry (e.g. Applesoft HGR -> TEXT -> CALL 8192).
;   - Restores caller's 80STORE and HIRES state before printing through COUT
;     (avoiding 80-col firmware writes over main $0800+), and restores PAGE2
;     on exit when safe.
;   - Requires ALL THREE prerequisites for MAUX_READY=YES:
;     CMOS 65C02 + Enhanced IIe ROM ($FBB3=$06, $FBC0=$E0) + >= 4 aux banks.
;   - Checks ProDOS residency using MLI ($BF00=$4C), IRQ dispatcher ($BF03=$4C),
;     and MACHID ($BF98 bit 7) before calling MLI QUIT; returns via RTS when
;     launched disklessly (Monitor 2000G / Applesoft CALL 8192).
;
; Mailbox payload ($0300, "A2LB" header, state=2, fails=0, tool=1):
;   $0308: cpu_type    (0=NMOS6502, 1=CMOS65C02)
;   $0309: rom_fbb3
;   $030A: rom_fbc0
;   $030B: rom_fbbf
;   $030C: bank_cnt_lo
;   $030D: bank_cnt_hi
;   $030E: bank_hi
;   $030F: slotc3_raw  ($C017 & $80)
;   $0310..$0316: slot_type[0..6] for slots 1..7
;          (0=NONE, 1=SMARTPORT, 2=DISKII, 3=PRODOSBLK, 4=SSC,
;           5=MOUSE, 6=PRINTER, 7=PASCAL, 8=INT80)
;   $0317: maux_ready  (1=YES, 0=NO)
;   $0318: aux_ok      (1=bank 0 two-pattern test passed, 0=no aux detected)
;   $0319: rom_enh     (1=$FBB3==$06 && $FBC0==$E0, 0=otherwise)
;   $031A: hires_sv    (entry $C01D & $80)
;   $031B: s80_sv      (entry $C018 & $80)
;   $031C: pg2_sv      (entry $C01C & $80)

        .setcpu "6502"          ; strictly NMOS 6502 safe!
        .include "../common/a2.inc"

RWBANK    = $C073
SETSLOTCX = $C006               ; W: map peripheral slot ROMs at $C100-$C7FF
SETINTCX  = $C007               ; W: map internal ROM at $C100-$C7FF
RDINTCX   = $C015               ; R bit 7: 1=internal CX ROM, 0=slot CX ROM
RDSLOTC3  = $C017               ; R bit 7: 1=slot C3 ROM, 0=internal C3 ROM
RD80STORE = $C018               ; R bit 7: 1=80STORE enabled
RDPAGE2   = $C01C               ; R bit 7: 1=PAGE2 selected
RDHIRES   = $C01D               ; R bit 7: 1=HIRES selected
CLRROM    = $CFFF               ; deselect any $C800 expansion ROM
PD_IRQJMP = $BF03               ; ProDOS 8 ALLOC_INTERRUPT/IRQ entry JMP
PD_MACHID = $BF98               ; ProDOS 8 MACHID byte (bit 7=1 on IIe)

        .zeropage
zp_start:
ptr:      .res 2
sptr:     .res 2
cntlo:    .res 1
cnthi:    .res 1
hi:       .res 1
cpu:      .res 1
cxraw:    .res 1
c3raw:    .res 1
hires_sv: .res 1
s80_sv:   .res 1
pg2_sv:   .res 1
aux_ok:   .res 1
rom_enh:  .res 1
slotn:    .res 1
b05:      .res 1
b07:      .res 1
b0b:      .res 1
b0c:      .res 1
mready:   .res 1
tmp:      .res 1
zp_end:
ZP_LEN    = zp_end - zp_start
        .assert ZP_LEN <= 128, error, "ZP_LEN exceeds signed BPL loop range"

        .segment "CODE"
start:
        ; ---- 0. Save caller's zero page ($06-$1B, incl. Applesoft USR vector) ----
        ldx #ZP_LEN-1
@zp_sv: lda zp_start,x
        sta zpsave,x
        dex
        bpl @zp_sv

        ; ---- 1. CPU detection (NMOS 6502 vs CMOS 65C02) ----
        sei
        sed
        clc
        lda #$99
        adc #$01                ; BCD 99+01=$00; NMOS Z=0 ($9A), CMOS Z=1 ($00)
        php
        cld
        pla
        and #$02                ; isolate Z bit
        beq @nmos
        lda #1
        bne @setcpu
@nmos:  lda #0
@setcpu:
        sta cpu
        cli

        ; ---- 2. Non-destructive Aux / RAMWorks bank probe ----
        lda #0
        sta cntlo
        sta cnthi
        sta hi
        sta aux_ok

        sei
        ; Save caller's HIRES, 80STORE, PAGE2 softswitches (A2-006 Findings 1 & 6)
        lda RDHIRES
        and #$80
        sta hires_sv
        lda RD80STORE
        and #$80
        sta s80_sv
        lda RDPAGE2
        and #$80
        sta pg2_sv

        ; Clear HIRES *before* SET80STORE+HISCR so $2000-$3FFF stays MAIN RAM!
        sta LORES
        sta SET80STORE
        sta HISCR               ; $0400-$07FF -> aux bank selected by RWBANK

        ; 2a. Save aux $0400/$0401 for all bank IDs 0..255
        ldx #0
@sv:    stx RWBANK
        lda $0400
        sta save0,x
        lda $0401
        sta save1,x
        inx
        bne @sv

        ; 2b. Verify aux bank 0 actually exists (2 distinct patterns)
        lda #0
        sta RWBANK
        lda #$5A
        sta $0400
        lda #$A5
        sta $0401
        lda $0400
        cmp #$5A
        bne @noaux
        lda $0401
        cmp #$A5
        bne @noaux
        lda #$A5
        sta $0400
        lda #$5A
        sta $0401
        lda $0400
        cmp #$A5
        bne @noaux
        lda $0401
        cmp #$5A
        bne @noaux
        lda #1
        sta aux_ok

        ; 2c. Write bank signatures descending (255..0) so lower bank wins aliases
        ldx #$FF
@wr:    stx RWBANK
        stx $0400
        txa
        eor #$A5
        sta $0401
        dex
        cpx #$FF
        bne @wr

        ; 2d. Read back ascending (0..255) to count distinct present banks
        ldx #0
@rd:    stx RWBANK
        cpx $0400
        bne @nxtb
        txa
        eor #$A5
        cmp $0401
        bne @nxtb
        stx hi
        inc cntlo
        bne @nxtb
        inc cnthi
@nxtb:  inx
        bne @rd

@noaux:
        ; 2e. Restore saved bytes descending (255..0) so bank 0 wins on aliases
        ldx #$FF
@rs:    stx RWBANK
        lda save0,x
        sta $0400
        lda save1,x
        sta $0401
        dex
        cpx #$FF
        bne @rs

        ; Restore bank 0, Page 1 (safe while executing at $2000), and caller's
        ; 80STORE + HIRES state before calling Monitor COUT (Findings 1 & 6).
        lda #0
        sta RWBANK
        sta LOWSCR
        lda s80_sv
        beq @clr_s80
        sta SET80STORE
        jmp @rest_hr
@clr_s80:
        sta CLR80STORE
@rest_hr:
        lda hires_sv
        beq @clr_hr
        sta HIRES               ; safe: LOWSCR active so $2000-$3FFF is MAIN RAM
        jmp @sw_done
@clr_hr:
        sta LORES
@sw_done:
        cli

        ; ---- 3. Passive read-only slot ROM scan (slots 1..7) ----
        sei
        lda RDINTCX
        and #$80
        sta cxraw
        beq @cx_ok
        sta SETSLOTCX           ; temporarily expose peripheral slot ROMs
@cx_ok:
        lda RDSLOTC3
        and #$80
        sta c3raw

        ldx #0                  ; slot index 0..6 => slot 1..7
@sloop:
        stx slotn
        inx                     ; X = slot number 1..7
        cpx #3
        bne @doscan
        lda c3raw
        bne @doscan             ; bit 7 set => external slot 3 ROM active
        ; Internal 80-col ROM active: do NOT read $C3xx (avoids INTC8ROM)
        ldx slotn
        lda #8                  ; INT80
        sta slot_type,x
        lda #0
        sta slot_b05,x
        sta slot_b07,x
        sta slot_b0b,x
        sta slot_b0c,x
        jmp @snext

@doscan:
        ; ptr = $C000 + (slot << 8)
        lda #0
        sta ptr
        txa
        clc
        adc #$C0
        sta ptr+1

        ; Read side-effect-free offsets ($05, $07, $0B, $0C) first
        ldy #$05
        lda (ptr),y
        sta b05
        ldy #$07
        lda (ptr),y
        sta b07
        ldy #$0B
        lda (ptr),y
        sta b0b
        ldy #$0C
        lda (ptr),y
        sta b0c

        ldx slotn
        lda b05
        sta slot_b05,x
        lda b07
        sta slot_b07,x
        lda b0b
        sta slot_b0b,x
        lda b0c
        sta slot_b0c,x

        ; Check Pascal 1.1 Generic Firmware ($05=$38, $07=$18, $0B=$01)
        lda b05
        cmp #$38
        bne @chk_pd
        lda b07
        cmp #$18
        bne @chk_pd
        lda b0b
        cmp #$01
        bne @chk_pd
        lda b0c
        cmp #$31
        beq @t_ssc
        cmp #$20
        beq @t_mouse
        cmp #$10
        beq @t_prn
        cmp #$11
        beq @t_prn
        lda #7                  ; PASCAL (other)
        bne @store_t
@t_ssc:
        lda #4                  ; SSC
        bne @store_t
@t_mouse:
        lda #5                  ; MOUSE
        bne @store_t
@t_prn:
        lda #6                  ; PRINTER
        bne @store_t

@chk_pd:
        ; Check ProDOS / SmartPort / Disk II ($05=$03, $07=$00 or $3C, $03=$00,
        ; then $01=$20) to minimize any chance of touching VIA $Cn01 on a non-ROM slot.
        lda b05
        cmp #$03
        bne @t_none
        lda b07
        beq @chk_pd3            ; $07=$00 candidate SmartPort
        cmp #$3C
        bne @t_none             ; require known SmartPort ($00) or Disk II ($3C)
@chk_pd3:
        ldy #$03
        lda (ptr),y
        bne @t_none
        ldy #$01
        lda (ptr),y
        cmp #$20
        bne @t_none
        lda b07
        beq @t_sp
        lda #2                  ; DISKII
        bne @store_t
@t_sp:
        lda #1                  ; SMARTPORT
        bne @store_t
@t_none:
        lda #0                  ; NONE (empty or ROM-less I/O card)
@store_t:
        ldx slotn
        sta slot_type,x

@snext:
        ldx slotn
        inx
        cpx #7
        beq @sdone
        jmp @sloop
@sdone:
        bit CLRROM              ; deselect any $C800 expansion ROM
        lda cxraw
        beq @cx_restored
        sta SETINTCX            ; restore internal CX ROM if it was active
@cx_restored:
        cli

        ; ---- 4. Check Enhanced IIe ROM and compute maux readiness (Finding 7) ----
        lda #0
        sta rom_enh
        sta mready
        lda $FBB3
        cmp #$06
        bne @not_enh
        lda $FBC0
        cmp #$E0
        bne @not_enh
        lda #1
        sta rom_enh
@not_enh:
        lda cpu
        beq @notrdy             ; requires CMOS 65C02
        lda rom_enh
        beq @notrdy             ; requires Enhanced IIe ROM ($06/$E0)
        lda aux_ok
        beq @notrdy             ; requires working aux RAM
        lda cnthi
        bne @isrdy              ; >= 256 banks
        lda cntlo
        cmp #4
        bcc @notrdy             ; < 4 banks (< 256 KiB aux)
@isrdy:
        lda #1
        sta mready
@notrdy:

        ; ---- 5. Populate test mailbox ($0300) ----
        ldx #0
@mb:    lda mbhdr,x
        sta MBOX,x
        inx
        cpx #8
        bne @mb
        lda cpu
        sta MBOX+8
        lda $FBB3
        sta MBOX+9
        lda $FBC0
        sta MBOX+10
        lda $FBBF
        sta MBOX+11
        lda cntlo
        sta MBOX+12
        lda cnthi
        sta MBOX+13
        lda hi
        sta MBOX+14
        lda c3raw
        sta MBOX+15
        ldx #0
@mbs:   lda slot_type,x
        sta MBOX+16,x
        inx
        cpx #7
        bne @mbs
        lda mready
        sta MBOX+23
        lda aux_ok
        sta MBOX+24
        lda rom_enh
        sta MBOX+25
        lda hires_sv
        sta MBOX+26
        lda s80_sv
        sta MBOX+27
        lda pg2_sv
        sta MBOX+28

        ; ---- 6. Print human + machine-readable report (40-col safe) ----
        jsr HOME
        lda #<s_hdr
        ldx #>s_hdr
        jsr print_str
        jsr CROUT

        ; Line 2: CPU=... ROM=... ID=xx/xx/xx
        lda #<s_cpu
        ldx #>s_cpu
        jsr print_str
        lda cpu
        bne @p_cmos
        lda #<s_nmos
        ldx #>s_nmos
        jmp @p_cpu2
@p_cmos:
        lda #<s_cmos
        ldx #>s_cmos
@p_cpu2:
        jsr print_str

        lda #<s_rom
        ldx #>s_rom
        jsr print_str
        lda $FBB3
        cmp #$06
        bne @r_oth
        lda $FBC0
        cmp #$E0
        beq @r_enh
        cmp #$EA
        beq @r_unenh
        cmp #$00
        beq @r_iic
@r_oth:
        lda #<s_roth
        ldx #>s_roth
        jmp @p_rom2
@r_enh:
        lda #<s_renh
        ldx #>s_renh
        jmp @p_rom2
@r_unenh:
        lda #<s_runenh
        ldx #>s_runenh
        jmp @p_rom2
@r_iic:
        lda #<s_riic
        ldx #>s_riic
@p_rom2:
        jsr print_str
        lda #<s_id
        ldx #>s_id
        jsr print_str
        lda $FBB3
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        lda $FBC0
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        lda $FBBF
        jsr PRBYTE
        jsr CROUT

        ; Line 3: RAM=... BANKS=xxxx HIGH=xx
        lda #<s_ram
        ldx #>s_ram
        jsr print_str
        lda aux_ok
        beq @ram_64
        lda cnthi
        bne @ram_rw
        lda cntlo
        beq @ram_64
        cmp #1
        beq @ram_128
@ram_rw:
        lda #<s_rw
        ldx #>s_rw
        jmp @p_ram2
@ram_64:
        lda #<s_64k
        ldx #>s_64k
        jmp @p_ram2
@ram_128:
        lda #<s_128k
        ldx #>s_128k
@p_ram2:
        jsr print_str
        lda #<s_banks
        ldx #>s_banks
        jsr print_str
        lda cnthi
        jsr PRBYTE
        lda cntlo
        jsr PRBYTE
        lda #<s_high
        ldx #>s_high
        jsr print_str
        lda hi
        jsr PRBYTE
        jsr CROUT

        ; Line 4: AUX_CHECK & saved video/mapping state
        lda #<s_auxchk
        ldx #>s_auxchk
        jsr print_str
        lda aux_ok
        bne @p_auxok
        lda #<s_none
        ldx #>s_none
        jmp @p_aux2
@p_auxok:
        lda #<s_pass
        ldx #>s_pass
@p_aux2:
        jsr print_str
        lda #<s_sw
        ldx #>s_sw
        jsr print_str
        lda hires_sv
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        lda s80_sv
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        lda pg2_sv
        jsr PRBYTE
        jsr CROUT

        ; Passive slot ROM summary
        lda #<s_slots
        ldx #>s_slots
        jsr print_str
        jsr CROUT

        ldx #0
@ploop:
        stx slotn
        lda #'S'+$80
        jsr COUT
        txa
        clc
        adc #'1'+$80
        jsr COUT
        lda #'='+$80
        jsr COUT

        ldx slotn
        lda slot_type,x
        asl a
        tay
        lda stname_lo,y
        sta tmp
        lda stname_lo+1,y
        tax
        lda tmp
        jsr print_str

        lda #' '+$80
        jsr COUT
        ldx slotn
        lda slot_type,x
        cmp #8
        bne @pbytes
        lda #<s_c3off
        ldx #>s_c3off
        jsr print_str
        jmp @pnext

@pbytes:
        ldx slotn
        lda slot_b05,x
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        ldx slotn
        lda slot_b07,x
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        ldx slotn
        lda slot_b0b,x
        jsr PRBYTE
        lda #'/'+$80
        jsr COUT
        ldx slotn
        lda slot_b0c,x
        jsr PRBYTE

@pnext:
        jsr CROUT
        ldx slotn
        inx
        cpx #7
        beq @pdone
        jmp @ploop
@pdone:

        ; Final readiness verdict (distinguishes prerequisites from inventory)
        lda #<s_rdy
        ldx #>s_rdy
        jsr print_str
        lda mready
        beq @p_no
        lda #<s_yes
        ldx #>s_yes
        jsr print_str
        jmp @done_pr
@p_no:
        lda #<s_no
        ldx #>s_no
        jsr print_str
        lda cpu
        bne @chk_need_rom
        lda #<s_need_cpu
        ldx #>s_need_cpu
        jsr print_str
        jmp @done_pr
@chk_need_rom:
        lda rom_enh
        bne @p_need_ram
        lda #<s_need_rom
        ldx #>s_need_rom
        jsr print_str
        jmp @done_pr
@p_need_ram:
        lda #<s_need_ram
        ldx #>s_need_ram
        jsr print_str
@done_pr:
        jsr CROUT
        lda #<s_done
        ldx #>s_done
        jsr print_str
        jsr CROUT

        ; Restore PAGE2 on exit only if doing so won't map $2000-$3FFF to aux
        lda pg2_sv
        beq @chk_exit
        lda s80_sv
        and hires_sv
        bne @chk_exit
        sta HISCR

@chk_exit:
        ; Restore caller's zero page ($06-$1B) before returning to Applesoft/Monitor/ProDOS
        ldx #ZP_LEN-1
@zp_rs: lda zpsave,x
        sta zp_start,x
        dex
        bpl @zp_rs

        ; Exit safely (Note 11): verify ProDOS MLI ($BF00=$4C), IRQ JMP
        ; ($BF03=$4C), and Apple IIe MACHID bit 7 ($BF98 & $80) before MLI QUIT.
        lda MLI
        cmp #$4C
        bne @diskless_ret
        lda PD_IRQJMP
        cmp #$4C
        bne @diskless_ret
        lda PD_MACHID
        bpl @diskless_ret
        jmp wait_quit
@diskless_ret:
        rts

; Print NUL-terminated ASCII string at A (lo), X (hi) with high bit set.
print_str:
        sta sptr
        stx sptr+1
        ldy #0
@l:     lda (sptr),y
        beq @r
        ora #$80
        jsr COUT
        iny
        bne @l
@r:     rts

        .include "../common/progutil.inc"

        .segment "RODATA"
mbhdr:      .byte "A2LB", 2, 0, 0, 1
mbdata = mbhdr
mbdata_len = 8

s_hdr:      .byte "HWPROBE V2 (NON-DESTRUCTIVE)", 0
s_cpu:      .byte "CPU=", 0
s_nmos:     .byte "NMOS6502", 0
s_cmos:     .byte "CMOS65C02", 0
s_rom:      .byte " ROM=", 0
s_renh:     .byte "IIE_ENH", 0
s_runenh:   .byte "IIE_UNENH", 0
s_riic:     .byte "IIC", 0
s_roth:     .byte "OTHER", 0
s_id:       .byte " ID=", 0
s_ram:      .byte "RAM=", 0
s_64k:      .byte "64K_MAIN", 0
s_128k:     .byte "128K_AUX", 0
s_rw:       .byte "RAMWORKS", 0
s_banks:    .byte " BANKS=", 0
s_high:     .byte " HIGH=", 0
s_auxchk:   .byte "AUX_CHECK=", 0
s_pass:     .byte "PASS", 0
s_none:     .byte "NONE", 0
s_sw:       .byte " SW=", 0
s_slots:    .byte "SLOTS (PASSIVE ROM ONLY):", 0
s_c3off:    .byte "SLOTC3=00", 0
s_rdy:      .byte "MAUX_READY=", 0
s_yes:      .byte "YES", 0
s_no:       .byte "NO ", 0
s_need_cpu: .byte "NEED=65C02", 0
s_need_rom: .byte "NEED=ENH_ROM", 0
s_need_ram: .byte "NEED=RAMWORKS", 0
s_done:     .byte "HWPROBE DONE", 0

st_none:    .byte "NONE", 0
st_sp:      .byte "SMARTPORT", 0
st_d2:      .byte "DISKII", 0
st_pb:      .byte "PRODOSBLK", 0
st_ssc:     .byte "SSC", 0
st_mse:     .byte "MOUSE", 0
st_prn:     .byte "PRINTER", 0
st_pas:     .byte "PASCAL", 0
st_i80:     .byte "INT80", 0

stname_lo:
        .word st_none, st_sp, st_d2, st_pb, st_ssc, st_mse, st_prn, st_pas, st_i80

        .segment "BSS"
zpsave:     .res ZP_LEN
save0:      .res 256
save1:      .res 256
slot_type:  .res 7
slot_b05:   .res 7
slot_b07:   .res 7
slot_b0b:   .res 7
slot_b0c:   .res 7
