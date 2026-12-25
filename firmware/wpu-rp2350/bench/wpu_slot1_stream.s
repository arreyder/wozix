; wpu_slot1_stream.s - A2-3684: 65C02 guest streaming probe for the
; Slot-1 WPU fast plane (ops 3-8), run under tests/wpu_slot1_sim.c.
;
; Builds a deterministic 300-byte payload at $5000
; (byte[i] = (0x11 + 29*i) & $FF, the bench fill pattern), then:
;   SHA-256 stream: INIT(7) UPDATE(65) UPDATE(0) FINAL(228)
;       -> 32-byte digest at $7100, RESULT regs snapshot at $7120
;   CRC-32 stream:  INIT(0) UPDATE(64) FINAL(236)
;       -> 4-byte LE CRC at $7124
;   one-shot CRC-32 of the same 300 B -> $7128 (must equal stream)
;   SHA-256 UPDATE with no open stream -> STATUS at $0071,
;       error code at $0072 (expect ERR|5 NO_STREAM)
;   probe CAPS at $0074 (expect $1F), then CTRL.RESET.
; Halts at stream_done. Driver: tests/test_wpu_slot1_stream65.py.
        .setcpu "65C02"
        .segment "START"
        .export start, stream_done

S1_FIFO     = $C096
S1_OP       = $C097
S1_LENLO    = $C098
S1_LENHI    = $C099
S1_RES0     = $C09A
S1_STATUS   = $C094
S1_CTRL     = $C095
S1_CAPS     = $C093
S1_OUTLO    = $C09E
S1_OUTHI    = $C09F

BUF         = $5000
OUT         = $7100

PTR_LO      = $50
PTR_HI      = $51
CNT_LO      = $52
CNT_HI      = $53
DST_LO      = $54
DST_HI      = $55
JOB_OP      = $56

        .segment "START"
start:
        lda S1_CAPS
        sta $74
        ; build 300-byte payload at $5000
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda #44
        sta CNT_LO
        lda #$01
        sta CNT_HI
        lda #$11
        sta $57             ;pattern accumulator cell
        ldy #0
fill:   lda CNT_LO
        ora CNT_HI
        beq afterfill
        lda $57
        sta (PTR_LO),Y
        clc
        adc #$1D
        sta $57
        iny
        bne @skip
        inc PTR_HI
@skip:  lda CNT_LO
        bne @dec
        dec CNT_HI
@dec:   dec CNT_LO
        bra fill
afterfill:
        ; ---- SHA-256 stream: INIT(7) ----
        lda #3
        sta JOB_OP
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda #7
        sta CNT_LO
        stz CNT_HI
        jsr run_job
        ; ---- SHA-256 UPDATE(65) ----
        lda #4
        sta JOB_OP
        lda #<(BUF+7)
        sta PTR_LO
        lda #>(BUF+7)
        sta PTR_HI
        lda #65
        sta CNT_LO
        stz CNT_HI
        jsr run_job
        ; ---- SHA-256 UPDATE(0) ----
        lda #4
        sta JOB_OP
        stz CNT_LO
        stz CNT_HI
        jsr run_job
        ; ---- SHA-256 FINAL(228) -> $7100 ----
        lda #5
        sta JOB_OP
        lda #<(BUF+72)
        sta PTR_LO
        lda #>(BUF+72)
        sta PTR_HI
        lda #228
        sta CNT_LO
        stz CNT_HI
        lda #<OUT
        sta DST_LO
        lda #>OUT
        sta DST_HI
        jsr run_job_drain
        ; RESULT snapshot -> $7120
        lda S1_RES0
        sta $7120
        lda S1_RES0+1
        sta $7121
        lda S1_RES0+2
        sta $7122
        lda S1_RES0+3
        sta $7123
        ; ---- CRC-32 stream: INIT(0) ----
        lda #6
        sta JOB_OP
        stz CNT_LO
        stz CNT_HI
        jsr run_job
        ; ---- CRC-32 UPDATE(64) ----
        lda #7
        sta JOB_OP
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda #64
        sta CNT_LO
        stz CNT_HI
        jsr run_job
        ; ---- CRC-32 FINAL(236) -> $7124 ----
        lda #8
        sta JOB_OP
        lda #<(BUF+64)
        sta PTR_LO
        lda #>(BUF+64)
        sta PTR_HI
        lda #236
        sta CNT_LO
        stz CNT_HI
        lda #<$7124
        sta DST_LO
        lda #>$7124
        sta DST_HI
        jsr run_job_drain
        ; ---- one-shot CRC-32(300) -> $7128 ----
        lda #1
        sta JOB_OP
        lda #<BUF
        sta PTR_LO
        lda #>BUF
        sta PTR_HI
        lda #44
        sta CNT_LO
        lda #$01
        sta CNT_HI
        lda #<$7128
        sta DST_LO
        lda #>$7128
        sta DST_HI
        jsr run_job_drain
        ; ---- SHA-256 UPDATE with no stream: expect ERR|5 ----
        lda #4
        sta JOB_OP
        stz CNT_LO
        stz CNT_HI
        jsr run_job_nopoll
        lda S1_STATUS
        sta $71
        and #$1F
        sta $72
        ; ---- RESET, then halt ----
        lda #$01
        sta S1_CTRL
stream_done:
        jmp stream_done

; Stage CNT bytes from (PTR),Y=0 into FIFO, set OP/IN_LEN, START,
; poll to DONE. No drain. Clobbers A/X/Y/PTR/CNT.
run_job:
        jsr stage_and_start
        bra poll_done
; Same, then drain OUT_LEN bytes from FIFO to (DST).
run_job_drain:
        jsr stage_and_start
        jsr poll_done
        lda S1_OUTLO
        sta CNT_LO
        lda S1_OUTHI
        sta CNT_HI
        ldy #0
drain:  lda CNT_LO
        ora CNT_HI
        beq drain_done
        lda S1_FIFO
        sta (DST_LO),Y
        iny
        bne @skip
        inc DST_HI
@skip:  lda CNT_LO
        bne @dec
        dec CNT_HI
@dec:   dec CNT_LO
        bra drain
drain_done:
        rts
; Stage + START only (for the synchronous-error probe).
run_job_nopoll:
        jsr stage_and_start
        rts
stage_and_start:
        lda CNT_LO
        sta $58
        lda CNT_HI
        sta $59
        ldy #0
feed:   lda CNT_LO
        ora CNT_HI
        beq feed_done
        lda (PTR_LO),Y
        sta S1_FIFO
        iny
        bne @skip
        inc PTR_HI
@skip:  lda CNT_LO
        bne @dec
        dec CNT_HI
@dec:   dec CNT_LO
        bra feed
feed_done:
        lda JOB_OP
        sta S1_OP
        ; IN_LEN = staged count saved at entry ($58/$59).
        lda $58
        sta S1_LENLO
        lda $59
        sta S1_LENHI
        lda #$80
        sta S1_CTRL
        rts
poll_done:
        lda S1_STATUS
        bmi @done
        and #$20
        beq poll_done
        ; ERR: record STATUS at $71 and return so the driver
        ; reports the failing job instead of hanging the sim.
        lda S1_STATUS
        sta $71
        rts
@done:  rts
