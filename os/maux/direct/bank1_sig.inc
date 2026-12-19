;---------------------------------------------------------------
; procsig2.s -- the two SIGNAL SYSCALL handlers, split from
; procsig.s 2026-09-02. These need process.s's syscall plumbing
; (PCPI_CALLPARM / PRC_RET_OK* / PRC_FAIL_A), so a scheduler
; unit test (schedtest_*) that puts procsig.s for SCH_CREATE's
; PRC_SIG_ZRO hook must NOT drag them in. Full kernels put both;
; the primitives in procsig.s use only PCB_*/RUNQ_* and stand
; alone. One assembly stream, put immediately after procsig.s.
;---------------------------------------------------------------
;---------------------------------------------------------------
; PRC_SIGNAL -- SYS_SIGNAL(signo, action), syscall context.
; Returns the previous action (docs/SIGNALS.md sec 2). Setting
; any action other than CATCH also clears the signal's pending
; bit -- an ignored-away signal must not fire a stale trap the
; moment CATCH comes back.
;---------------------------------------------------------------
b1_signal:
        lda    #2
        jsr    K_PCPI_CALLPARM
        bcc    @L8084
        rts    
@L8084:
        lda    K_PRC_PARM+0
        beq    @L8098 ;signo 0
        cmp    #9
        beq    @L8098 ;SIGKILL: never
        cmp    #16
        bcs    @L8098
        lda    K_PRC_PARM+1
        cmp    #K_SIGA_CATCH+1
        bcc    @L809B ;incl. handler addresses:
@L8098:
        jmp    @L8151 ;body outgrew the beq's
@L809B:
        lda    K_PRC_PARM+0
        jsr    K_PRC_SIGBIT
        lda    K_CURPID
        jsr    K_PRC_SIG_RD
        lda    #K_SIGA_CATCH
        sta    K_PSG_OLD
        lda    K_PCB_SCRATCH+0
        and    K_SIGB_LO
        bne    @L80D6
        lda    K_PCB_SCRATCH+1
        and    K_SIGB_HI
        bne    @L80D6
        lda    #K_SIGA_IGN
        sta    K_PSG_OLD
        lda    K_PCB_SCRATCH+2
        and    K_SIGB_LO
        bne    @L80D6
        lda    K_PCB_SCRATCH+3
        and    K_SIGB_HI
        bne    @L80D6
        lda    #K_SIGA_DFL
        sta    K_PSG_OLD
@L80D6: ;-- the complement masks, for clearing
        lda    K_SIGB_LO
        eor    #$FF
        sta    K_PSG_NLO
        lda    K_SIGB_HI
        eor    #$FF
        sta    K_PSG_NHI
        lda    K_PCB_SCRATCH+0
        and    K_PSG_NLO
        ldx    K_PRC_PARM+1
        cpx    #K_SIGA_CATCH
        bne    @L80F6
        ora    K_SIGB_LO
@L80F6:
        ldy    #0
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+1
        and    K_PSG_NHI
        cpx    #K_SIGA_CATCH
        bne    @L8108
        ora    K_SIGB_HI
@L8108:
        ldy    #1
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+2
        and    K_PSG_NLO
        cpx    #K_SIGA_IGN
        bne    @L811A
        ora    K_SIGB_LO
@L811A:
        ldy    #2
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+3
        and    K_PSG_NHI
        cpx    #K_SIGA_IGN
        bne    @L812C
        ora    K_SIGB_HI
@L812C:
        ldy    #3
        jsr    K_PRC_SIGWRB
        cpx    #K_SIGA_CATCH
        beq    @L814B
        lda    K_PCB_SCRATCH+4
        and    K_PSG_NLO
        ldy    #4
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+5
        and    K_PSG_NHI
        ldy    #5
        jsr    K_PRC_SIGWRB
@L814B:
        lda    K_PSG_OLD
        jmp    K_PRC_RET_OK_A
@L8151:
        lda    #K_ERR_INVAL
        jmp    K_PRC_FAIL_A
;---------------------------------------------------------------
; PRC_SIGPEND -- SYS_SIGPEND(), syscall context. Pop the lowest
; pending signo (fetch-and-clear one bit); 0 = none. No
; parameter block -- the register-carried parms pointer is
; ignored, SYS_FORK's own precedent.
;---------------------------------------------------------------
b1_sigpend:
        lda    K_CURPID
        jsr    K_PRC_SIG_RD
        ldx    #1
@L815E:
        cpx    #16
        beq    @L8179
        txa    
        jsr    K_PRC_SIGBIT
        lda    K_SIGB_LO
        and    K_PCB_SCRATCH+4
        bne    @L817C
        lda    K_SIGB_HI
        and    K_PCB_SCRATCH+5
        bne    @L817C
        inx    
        bra    @L815E
@L8179:
        jmp    K_PRC_RET_OK0
@L817C:
        lda    K_SIGB_LO
        eor    #$FF
        and    K_PCB_SCRATCH+4
        ldy    #4
        jsr    K_PRC_SIGWRB
        lda    K_SIGB_HI
        eor    #$FF
        and    K_PCB_SCRATCH+5
        ldy    #5
        jsr    K_PRC_SIGWRB
        txa    
        jmp    K_PRC_RET_OK_A
;---------------------------------------------------------------
; PRC_SIG_DSP -- A = target pid (parm signo already in
; PRC_PARM+1): the SENDER's disposition question, for PRC_KILL.
; OUT: A = SIGA_DFL/SIGA_IGN/SIGA_CATCH for that target+signo.
; Clobbers K_PCB_PTR (the caller re-derives its PCB pointer).
;---------------------------------------------------------------
b1_sig_dsp:
        sta    K_PSG_TGT
        lda    K_PRC_PARM+1
        jsr    K_PRC_SIGBIT
        lda    K_PSG_TGT
        jsr    K_PRC_SIG_RD
        lda    K_PCB_SCRATCH+2
        and    K_SIGB_LO
        bne    @L81CC
        lda    K_PCB_SCRATCH+3
        and    K_SIGB_HI
        bne    @L81CC
        lda    K_PCB_SCRATCH+0
        and    K_SIGB_LO
        bne    @L81CF
        lda    K_PCB_SCRATCH+1
        and    K_SIGB_HI
        bne    @L81CF
        lda    #K_SIGA_DFL
        rts    
@L81CC:
        lda    #K_SIGA_IGN
        rts    
@L81CF:
        lda    #K_SIGA_CATCH
        rts    

;---------------------------------------------------------------
; PRC_SIG_TST -- carry SET iff the CURRENT process holds a
; pending CAUGHT signal. The whole ERR_INTR decision
; (docs/SIGNALS.md "the one delivery point"); called by
; PRC_BLCK_RTRY before it sleeps. A pending bit whose
; disposition has since left CATCH does not fire -- IGN never
; pends and DFL kills at the sender, so the mask pair is the
; truth.
;---------------------------------------------------------------
b1_sig_tst:
        lda    K_CURPID
        jsr    K_PRC_SIG_RD
        lda    K_PCB_SCRATCH+0
        and    K_PCB_SCRATCH+4
        bne    @L801C
        lda    K_PCB_SCRATCH+1
        and    K_PCB_SCRATCH+5
        bne    @L801C
        clc    
        rts    
@L801C:
        sec    
        rts    
;---------------------------------------------------------------
; PRC_SIG_ZRO -- A = pid: zero the whole SIG row. SCH_CREATE's
; hook, so a reused pid can never inherit a dead process's
; traps (the same reason SCH_CREATE zeroes PCB_BRK).
;---------------------------------------------------------------
b1_sig_zro:
        jsr    K_PRC_SIGROW
        jsr    K_PCB_ANX_ON
        ldy    #K_SIG_ENT_SIZE-1
        lda    #0
@L8028:
        sta    (K_PCB_PTR),y
        dey    
        bpl    @L8028
        jsr    K_PCB_ANX_OFF ;A2-1090: the flat $C004 bracket helper
        rts    
;---------------------------------------------------------------
; PRC_SIG_INH -- A = parent pid, X = child pid: V7 inheritance.
; Y=0 on entry selects spawn's rule (exec semantics: IGN copied,
; CATCH reset to DFL); Y=1 selects fork's (CATCH+IGN both).
; Pending starts empty in every child either way (SCH_CREATE
; zeroed the row; this only ORs the inherited masks in).
;---------------------------------------------------------------
b1_sig_inh:
        sta    K_PSG_PID ;parent, briefly
        stx    K_PSG_TGT
        sty    K_PSG_MODE
        lda    K_PSG_PID
        jsr    K_PRC_SIG_RD ;parent row -> scratch
        lda    K_PSG_TGT
        jsr    K_PRC_SIGROW ;K_PCB_PTR = child row
        lda    K_PCB_SCRATCH+2 ;IGN, both modes
        ldy    #2
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+3
        ldy    #3
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+6 ;A2-896: the session, both
        ldy    #6 ;modes (row byte 6 was spare)
        jsr    K_PRC_SIGWRB
        lda    K_PSG_MODE
        beq    @L8073 ;spawn: CATCH stays DFL
        lda    K_PCB_SCRATCH+0 ;fork: CATCH copies too
        ldy    #0
        jsr    K_PRC_SIGWRB
        lda    K_PCB_SCRATCH+1
        ldy    #1
        jsr    K_PRC_SIGWRB
@L8073:
        rts    
