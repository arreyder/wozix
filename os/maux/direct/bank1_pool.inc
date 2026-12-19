b1_pool_init:
        stz    K_POOL_N
        lda    #<b1_pool_addbank
        sta    K_POOL_ADD
        lda    #>b1_pool_addbank
        sta    K_POOL_ADD+1
        lda    #<b1_pool_release
        sta    K_POOL_REL
        lda    #>b1_pool_release
        sta    K_POOL_REL+1
        lda    #<b1_pool_syscall
        sta    K_POOL_SYS
        lda    #>b1_pool_syscall
        sta    K_POOL_SYS+1
        rts    
; POOL_ADDBANK: A = a distinct bank past the free list (from
; PRC_BANKPROBE). Kept while there is room. Preserves X.
b1_pool_addbank:
        ldy    K_POOL_N
        cpy    #K_POOL_MAX
        bcs    @L3B25
        sta    K_POOL_BANK,y
        lda    #0
        sta    K_POOL_OWNER,y
        inc    K_POOL_N
@L3B25:
        rts    
;---------------------------------------------------------------
; POOL_SYSCALL -- SYS_POOL (27), apple2-lab local (0004): the
; data pool. Banks the boot probe found beyond the process free
; list (process.s POOL_*), lent WHOLE to processes. The usable
; window of a pool bank is $0200-$BFFF (what BankCopy's RAMRD/
; RAMWRT path reaches; BankCopy checks only each chunk's start
; page, so the WHOLE range is checked here). Copies run inside
; the syscall, interrupt-masked like every BankCopy caller's
; (~39 cyc/B bank to bank): callers keep requests small (the
; SDK uses 1 KiB) to bound tick latency.
;
; Ownership is a software check (POOL_OWNER == K_CURPID), not
; protection: any native code can write $C073 itself.
;---------------------------------------------------------------
;-- (not moved) POOL_T
;-- (not moved) POOL_ST
b1_pool_syscall:
        lda    #9
        jsr    K_PCPI_CALLPARM
        bcc    @L3B33
        rts    
@L3B33:
        lda    K_PRC_PARM
        beq    @L3B5D
        cmp    #K_POOL_FREE
        beq    @L3B7B
        cmp    #K_POOL_READ
        bne    @L3B43
        jmp    b1_pool_rd
@L3B43:
        cmp    #K_POOL_WRITE
        bne    @L3B4A
        jmp    b1_pool_wr
@L3B4A:
        cmp    #K_POOL_COPY
        bne    @L3B51
        jmp    b1_pool_cp
@L3B51:
        cmp    #K_POOL_STAT
        bne    @L3B58
        jmp    b1_pool_statop
@L3B58:
        lda    #K_ERR_INVAL
        jmp    K_PRC_FAIL_A
@L3B5D:
        ldx    #0
@L3B5F:
        cpx    K_POOL_N
        bcs    @L3B76
        lda    K_POOL_OWNER,x
        beq    @L3B6C
        inx    
        bra    @L3B5F
@L3B6C:
        lda    K_CURPID
        sta    K_POOL_OWNER,x
        txa    
        jmp    K_PRC_RET_OK_A
@L3B76:
        lda    #K_ERR_NOMEM
        jmp    K_PRC_FAIL_A
@L3B7B:
        lda    K_PRC_PARM+1
        jsr    b1_pool_chk
        bcs    @L3B58
        stz    K_POOL_OWNER,x
        jmp    K_PRC_RET_OK0
; POOL_CHK: A = handle -> X = handle, carry clear if the caller
; owns it.
b1_pool_chk:
        cmp    K_POOL_N
        bcs    @L3B99
        tax    
        lda    K_POOL_OWNER,x
        cmp    K_CURPID
        bne    @L3B99
        clc    
        rts    
@L3B99:
        sec    
        rts    
; POOL_RANGE: X = PRC_PARM offset of a 16-bit address; carry
; clear if addr >= $0200 and addr + len (PRC_PARM+6) <= $C000.
b1_pool_range:
        lda    K_PRC_PARM+1,x
        cmp    #$02
        bcc    @L3BC1
        clc    
        lda    K_PRC_PARM,x
        adc    K_PRC_PARM+6
        sta    K_POOL_T
        lda    K_PRC_PARM+1,x
        adc    K_PRC_PARM+7
        bcs    @L3BC1
        cmp    #$C0
        bcc    @L3BBF
        bne    @L3BC1
        lda    K_POOL_T
        bne    @L3BC1
@L3BBF:
        clc    
        rts    
@L3BC1:
        sec    
        rts    
; both ranges of a READ/WRITE/COPY: pool side at +2, other
; at +4.
; Also caps the length at POOL_XMAX: BankCopy runs with I set
; (~39 cycles/byte bank to bank), so an uncapped 48 KB request
; would hold off every tick and device poll for ~1.9 s.
;-- (not moved) POOL_XMAX
b1_pool_ranges:
        lda    K_PRC_PARM+7
        cmp    #>K_POOL_XMAX
        bcc    @L3BD1
        bne    @L3BDE
        lda    K_PRC_PARM+6
        bne    @L3BDE
@L3BD1:
        ldx    #2
        jsr    b1_pool_range
        bcs    @L3BDD
        ldx    #4
        jsr    b1_pool_range
@L3BDD:
        rts    
@L3BDE:
        sec    
        rts    
; (ranges first: POOL_RANGES clobbers X, POOL_CHK returns the
; handle in X for the POOL_BANK lookup that follows)
b1_pool_rd:
        jsr    b1_pool_ranges
        bcs    b1_pool_inv
        lda    K_PRC_PARM+1
        jsr    b1_pool_chk
        bcs    b1_pool_inv
        lda    K_POOL_BANK,x
        sta    K_BC_SRCBANK
        lda    K_CURBANK
        sta    K_BC_DSTBANK
        bra    b1_pool_go
b1_pool_wr:
        jsr    b1_pool_ranges
        bcs    b1_pool_inv
        lda    K_PRC_PARM+1
        jsr    b1_pool_chk
        bcs    b1_pool_inv
        lda    K_POOL_BANK,x
        sta    K_BC_DSTBANK
        lda    K_CURBANK
        sta    K_BC_SRCBANK
        ldx    #4 ;caller buf is the SOURCE
        ldy    #2
        bra    b1_pool_go2
b1_pool_cp:
        jsr    b1_pool_ranges
        bcs    b1_pool_inv
        lda    K_PRC_PARM+8
        jsr    b1_pool_chk
        bcs    b1_pool_inv
        lda    K_POOL_BANK,x
        sta    K_BC_DSTBANK
        lda    K_PRC_PARM+1
        jsr    b1_pool_chk
        bcs    b1_pool_inv
        lda    K_POOL_BANK,x
        sta    K_BC_SRCBANK
        bra    b1_pool_go
b1_pool_inv:
        lda    #K_ERR_INVAL
        jmp    K_PRC_FAIL_A
; bank to bank: source address at PRC_PARM+X, dest at +Y
b1_pool_go:
        ldx    #2
        ldy    #4
b1_pool_go2:
        lda    K_PRC_PARM,x
        sta    K_BC_SRCADDR
        lda    K_PRC_PARM+1,x
        sta    K_BC_SRCADDR+1
        lda    K_PRC_PARM,y
        sta    K_BC_DSTADDR
        lda    K_PRC_PARM+1,y
        sta    K_BC_DSTADDR+1
        lda    #K_BC_KIND_BANK
        sta    K_BC_SRCKIND
        sta    K_BC_DSTKIND
        lda    K_PRC_PARM+6
        sta    K_BC_LEN
        lda    K_PRC_PARM+7
        sta    K_BC_LEN+1
        jsr    K_BankCopy
        lda    K_BC_ERR
        beq    @L3C7D
        jmp    b1_pool_inv
@L3C7D:
        jmp    K_PRC_RET_OK0
b1_pool_statop:
        lda    #4
        sta    K_PRC_PARM+6
        stz    K_PRC_PARM+7
        ldx    #4
        jsr    b1_pool_range
        bcc    @L3C92
        jmp    b1_pool_inv
@L3C92:
        lda    K_POOL_N
        sta    K_POOL_ST
        stz    K_POOL_ST+1
        stz    K_POOL_ST+2
        lda    #$BE ;pages per bank: $02-$BF
        sta    K_POOL_ST+3
        ldx    K_POOL_N
        beq    @L3CBF
@L3CA8:
        dex    
        lda    K_POOL_OWNER,x
        bne    @L3CB3
        inc    K_POOL_ST+1
        bra    @L3CBB
@L3CB3:
        cmp    K_CURPID
        bne    @L3CBB
        inc    K_POOL_ST+2
@L3CBB:
        cpx    #0
        bne    @L3CA8
@L3CBF:
        lda    #K_BC_KIND_MAIN
        sta    K_BC_SRCKIND
        lda    #<K_POOL_ST
        sta    K_BC_SRCADDR
        lda    #>K_POOL_ST
        sta    K_BC_SRCADDR+1
        lda    #K_BC_KIND_BANK
        sta    K_BC_DSTKIND
        lda    K_CURBANK
        sta    K_BC_DSTBANK
        lda    K_PRC_PARM+4
        sta    K_BC_DSTADDR
        lda    K_PRC_PARM+5
        sta    K_BC_DSTADDR+1
        lda    #4
        jsr    K_BC_LENZ
        jsr    K_BankCopy
        lda    K_BC_ERR
        beq    @L3CF5
        jmp    b1_pool_inv
@L3CF5:
        jmp    K_PRC_RET_OK0
; POOL_RELEASE: A = a dead pid (= its bank, from PRC_FREE_BANK):
; return every pool bank it holds. Preserves A.
b1_pool_release:
        pha    
        sta    K_POOL_T
        ldx    K_POOL_N
        beq    @L3D11
@L3D01:
        dex    
        lda    K_POOL_OWNER,x
        cmp    K_POOL_T
        bne    @L3D0D
        stz    K_POOL_OWNER,x
@L3D0D:
        cpx    #0
        bne    @L3D01
@L3D11:
        pla    
        rts    
