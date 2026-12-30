; wozix_gate_harness.s -- a2emu65 proof of the direct.s Wozix gate.
; The script extracts the gate bytes verbatim from os/maux/direct/direct.s
; (WOZIX-DISPATCH + WOZIX-GATE windows) into wozix_gate_extract.s and
; assembles this harness around them. Scenario knobs via ca65 -D:
; TEST_BANKS, TEST_VERSION, TEST_LC (0/1), TEST_SLOTS, TEST_SWAP (le16 lo).
; Result at Main $0200: woz_mode, $0201 woz_slots, $0202-$0205 woz_swap,
; $0206 RWBANK readback, $0207 FF when Main ZP/stack patterns survive.
        .setcpu "65C02"

BI          = $0300
BI_VERSION  = 4
BI_HW       = 8
BI_BANKS    = 9
BI_FS_START = 16
BI_SLOT     = 10
BI_UNIT     = 11
BI_SP_ENTRY = 12
BI_KERNEL   = 34
.ifndef TEST_KERNEL
TEST_KERNEL = 0
.endif
BI_SWAP_START = 100
BI_SWAP_SLOTS = 104
BIH_LC      = $04
MIN_BANKS   = 61
RWBANK      = $C073
WOZ_SLIM_VEC = $BFEC
WOZ_EXEC_VEC = $BFEE
WOZ_EXIT_VEC = $BFF0

        .segment "CODE"
        .export start, halt_loop
start:
        sei
        cld
        ldx #$F7
        txs
        ; Main ZP $80-$FF pattern (0x80+i), stack tail $01F8-$01FF (0x40+i)
        ldx #0
@zp:    txa
        clc
        adc #$80
        sta $80,x
        inx
        bne @zp
        ldx #0
@stk:   txa
        clc
        adc #$40
        sta $01F8,x
        inx
        cpx #8
        bne @stk
        ; kernel BSS precondition: gate cells zeroed
        stz woz_mode
        stz woz_slots
        stz woz_swap
        stz woz_swap+1
        stz woz_swap+2
        stz woz_swap+3
        stz woz_mounted
        lda #$FF
        sta WOZ_SLIM_VEC
        sta WOZ_SLIM_VEC+1
        sta WOZ_EXEC_VEC
        sta WOZ_EXEC_VEC+1
        sta WOZ_EXIT_VEC
        sta WOZ_EXIT_VEC+1
        stz $020C
        stz $0208
        stz $0209
        stz $020A
        stz $020B
        ; RWBANK garbage preset: the wozix entry must restore 0
        lda #59
        sta RWBANK
        ; crafted boot-info block at $0300
        lda #'A'
        sta BI+0
        lda #'2'
        sta BI+1
        lda #'B'
        sta BI+2
        lda #'I'
        sta BI+3
        lda #TEST_VERSION
        sta BI+BI_VERSION
        lda #TEST_BANKS
        sta BI+BI_BANKS
        lda #0
        sta BI+BI_FS_START
        sta BI+BI_FS_START+1
        sta BI+BI_FS_START+2
.if TEST_LC
        lda #BIH_LC
.else
        lda #0
.endif
        sta BI+BI_HW
        lda #<TEST_SWAP
        sta BI+BI_SWAP_START
        lda #>TEST_SWAP
        sta BI+BI_SWAP_START+1
        stz BI+BI_SWAP_START+2
        stz BI+BI_SWAP_START+3
        lda #TEST_SLOTS
        sta BI+BI_SWAP_SLOTS
        lda #TEST_KERNEL
        sta BI+BI_KERNEL
        ; local fixed-field copy, as init does (36 bytes)
        ldx #35
@bi:    lda BI,x
        sta bi,x
        dex
        bpl @bi
        jmp dispatch_entry

no_bi:      jmp no_bi_real
few_banks:  jmp few_banks_real
; Stand-in for the arena wz_boot_register (A2-1155): publishes the fake
; payload entry into all three vectors, as the real routine publishes
; mx_mount/sw128_store/sw128_load.
fake_register:
        lda #<fake_payload
        sta WOZ_SLIM_VEC
        lda #>fake_payload
        sta WOZ_SLIM_VEC+1
        lda #<fake_payload
        sta WOZ_EXEC_VEC
        lda #>fake_payload
        sta WOZ_EXEC_VEC+1
        lda #<fake_payload
        sta WOZ_EXIT_VEC
        lda #>fake_payload
        sta WOZ_EXIT_VEC+1
        rts
WOZ_REGISTER = fake_register
dispatch_entry:
        .include "wozix_gate_dispatch.s"
        jmp woz_common                ; dispatch fallthrough = RamWorks path
        .include "wozix_gate_block.s"
        .include "wozix_gate_hooks.s"
        jmp fail_done

sp_status:
        ; A2-1175: mirror spblk's buffer validation -- a zero sp_buf
        ; fails STATUS (the stock-128K NOROOT). The slim mount must
        ; point sp_buf at $0800 before calling, as vfs_mount does.
        lda sp_buf
        ora sp_buf+1
        beq @fail
        lda #TEST_SPOK
        beq @fail
        clc
        rts
@fail:  sec
        rts
no_root_far:
        jsr capture
        lda #$EE
        sta $0208
        jmp halt_loop
few_banks_real:
        lda #$EE
        sta $0200
        jmp halt_loop
no_bi_real:
        lda #$DD
        sta $0200
        jmp halt_loop
fail_done:
        lda #$EE
        sta $0200
        jmp halt_loop

; Real woz_common extracted verbatim from direct.s (A2-1157), with stub
; leaves. drvload_stub counts calls at $020E: woz_mode!=0 must skip it,
; the 64-bank control must call it exactly once. ENTRY becomes woz_done
; (the capture below) via the extractor's sed.
BI_FLAGS    = 20
BIF_SINGLE  = $01
BIF_TIMER_OFF = $10
LC_STAGE    = $0A00
K_COPYIN_LC = $E000
K_INIT_RC   = $020F
K_TIMER_FORCE = $020F
lc_stub_rts: rts
lc_copy = lc_stub_rts
vectors = lc_stub_rts
cell_ptr = lc_stub_rts
console = lc_stub_rts
shell = lc_stub_rts

; A2-1177: page-1 copy-stub install parity. K_INSTALL_COPY is what makes
; $0100 callable in the real kernel (entry2.s INSTALL_COPY); here it sets
; a sentinel. copyin_stub IS woz_common's census call through $0100: it
; records $5A when the install ran first and $EE at $020D when COPYIN_ENTRY
; is used un-installed -- exactly the pre-A2-1177 ordering, where the slim
; path jumped over K_INSTALL_COPY and executed uninitialized page-1 RAM.
K_INSTALL_COPY:
        lda #$5A
        sta copyin_ready
        rts
copyin_stub:
        lda copyin_ready
        cmp #$5A
        beq @ok
        lda #$EE
        sta $020D
        rts
@ok:    lda #$5A
        sta $020D
        rts
COPYIN_ENTRY = copyin_stub

; The real vfs_mount dispatch, extracted verbatim from direct.s
; (WOZ-PARITY window): install the copy stub, then take the slim jump or
; fall through to this harness's rts on the 64-bank control.
vfs_mount:
        .include "wozix_parity.s"
        rts

global_page:
        ; the real global_page zeroes $BF00-$BFFF before vectors/vfs_mount
        ; (A2-1155): every woz vector is published after this point.
        ldx #0
@gp:    stz $BF00,x
        inx
        bne @gp
        rts

drvload_stub:
        inc $020E
        rts
drvload = drvload_stub
; A2-1177: the real woz_slim_mount builds the SmartPort device list
; (DEVCNT/DEVLST) before it republishes sp_slot/sp_entry. The count lands
; at $0210, one past the 16-byte dump the gate has always taken, so every
; slim expectation below carries it: exactly one devices call.
devices:
        inc $0210
        rts
        .include "wozix_common.s"          ; woz_common: ... jmp woz_done

woz_done:
        jsr capture
        lda woz_mode
        beq @patcheck
        ; A2-1177: the real vfs_mount dispatch (included above) already
        ; ran the slim mount inside woz_common -- install, sp_status,
        ; block count, registration and payload dispatch. Capture it.
        lda woz_mounted
        sta $0208
.if TEST_PAYLOAD
        ; legacy "payload already registered" path: publish the vector as
        ; fake_register does and mount once more.
        lda #<fake_payload
        sta WOZ_SLIM_VEC
        lda #>fake_payload
        sta WOZ_SLIM_VEC+1
        jsr woz_slim_mount
        lda woz_mounted
        sta $0208
.endif
        lda #0
        jsr woz_exec_hook
        bcc @nocarry1
        lda $0209
        ora #1
        sta $0209
@nocarry1:
        lda woz_swap_dir
        sta $020A
        lda #1
        jsr woz_exit_hook
        lda woz_swap_dir
        sta $020B
        bcc @patcheck
        lda $0209
        ora #2
        sta $0209
@patcheck:
        lda #$FF
        sta $0207
        ldx #0
@zpc:   txa
        clc
        adc #$80
        cmp $80,x
        bne @bad
        inx
        bne @zpc
        ldx #0
@stkc:  txa
        clc
        adc #$40
        cmp $01F8,x
        bne @bad
        inx
        cpx #8
        bne @stkc
        bra halt_loop
@bad:   stz $0207
fake_payload:
        lda #$AA
        sta $020C
        lda #0
        rts
halt_loop:
        bra halt_loop

; $0200..$0206 capture, shared by the woz_done path and no_root_far (the
; mount fail halts before woz_done, but the gate's prefix still needs it).
capture:
        lda woz_mode
        sta $0200
        lda woz_slots
        sta $0201
        lda woz_swap
        sta $0202
        lda woz_swap+1
        sta $0203
        lda woz_swap+2
        sta $0204
        lda woz_swap+3
        sta $0205
        lda RWBANK
        sta $0206
        rts

        .segment "BSS"
bi:          .res 36
woz_mode:    .res 1
woz_swap:    .res 4
woz_slots:   .res 1
woz_mounted: .res 1
woz_swap_dir: .res 1
sp_slot:     .res 1
sp_entry:    .res 2
sp_vfs_unit: .res 1
sp_buf:      .res 2
blocks:      .res 4
copyin_ready: .res 1
