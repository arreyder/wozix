; bank1_nice.inc -- A2-1619: process priority, SYS_CRED ops 7 and 8.
;
; PRC_CRED (procspawn2.s) has already copied the 3-byte parm {op, a, b}
; into K_PRC_PARM and jumps here (jmp B1_NICE: a syscall runs with Apple LC
; bank 1 selected, the same entry kdisp.s gives B1_PSTAT) for every op it
; does not own, with A = the op.
;
;   op 7 CRED_GETNICE  a = a pid (0 = the caller): its nice in A, a signed
;                      byte the SDK sign-extends. ERR_INVAL past PCB_COUNT.
;   op 8 CRED_SETNICE  a = a pid (0 = the caller), b = the new nice, a signed
;                      byte clamped to -20..+19 (never refused for range).
;                      Root (uid 0) may set any pid to anything. Anyone else
;                      only a pid of its own uid, and only up (nicer, a
;                      lower priority): ERR_PERM. Unix's rule, one user
;                      table: the kernel has no CAP_SYS_NICE.
;   anything else      ERR_INVAL (as before this vector existed).
;
; K_NICE is the flat per-pid column sched.s owns (SCH_QSET reads it at every
; dispatch). A store here takes effect at that pid's next dispatch; the
; running slice is not cut short. No liveness test: a free slot's byte is
; overwritten by PRC_CRED_INH when the pid is next born, so writing it is
; harmless -- `renice` checks the pid with SYS_PSTAT first.
; CLOBBERS: A, X, Y. No $C0xx, no IRQ opcodes (check-bank1-map.py).

NICE_MIN = $EC                          ; -20
NICE_MAX = 19

b1_nice:
        cmp     #7                      ; CRED_GETNICE
        beq     @get
        cmp     #8                      ; CRED_SETNICE
        bne     @inval
        jsr     @target
        bcs     @inval
        lda     K_PRC_PARM+2            ; the new nice, clamped
        bpl     @pos
        cmp     #NICE_MIN
        bcs     @clamped
        lda     #NICE_MIN
        bne     @clamped                ; always
@pos:   cmp     #NICE_MAX+1
        bcc     @clamped
        lda     #NICE_MAX
@clamped:
        sta     K_PRC_PARM+2
        ldx     K_CURPID
        lda     K_UID_LO,x
        ora     K_UID_HI,x
        beq     @store                  ; root: anything
        lda     K_UID_LO,x            ; anyone else: its own uid's pid,
        cmp     K_UID_LO,y
        bne     @perm
        lda     K_UID_HI,x
        cmp     K_UID_HI,y
        bne     @perm
        lda     K_PRC_PARM+2            ; ... and new >= old (signed)
        sec
        sbc     K_NICE,y
        bvc     @nv
        eor     #$80
@nv:    bmi     @perm
@store: lda     K_PRC_PARM+2
        sta     K_NICE,y
        jmp     K_PRC_RET_OK0
@get:   jsr     @target
        bcs     @inval
        lda     K_NICE,y
        jmp     K_PRC_RET_OK_A
; @target: Y = the pid parm byte a names (0 = the caller); C set = past
; the table.
@target:
        lda     K_PRC_PARM+1
        bne     @t
        lda     K_CURPID
@t:     cmp     #K_PCB_COUNT
        tay
        rts
@perm:  lda     #K_ERR_PERM
        jmp     K_PRC_FAIL_A
@inval: lda     #K_ERR_INVAL
        jmp     K_PRC_FAIL_A
