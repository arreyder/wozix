; See K.PROCESS.TXT: "PRC_PSTAT -- read one process-table slot."
;
; PS-ARGS (docs/PS-ARGS.md, PS-ARGS-NOTES.md). The slot byte is
; slot (bits 0-5) + MODE (bits 6-7), and the answer is ALWAYS
; copied to the caller's buffer, so a caller that never sets a
; mode bit is byte-for-byte the old call:
;   mode 0 ($00)  the PSTAT_LEN head record (PID STATE WCHAN
;                 BANK PARENT EXITSTAT)
;   mode 1 ($40)  PSTAT_BLK raw bytes of that process's own
;                 $0200.. (its argv block as spawn staged it)
;   mode 2 ($80)  the spawned pathname's tag, LZ_PTH_SIZE bytes
;                 (length byte + chars), from the lazy-free slot
;                 for that bank; ERR_INVAL if the bank has none
; Modes 1 and 2 refuse an unused slot. Only the kernel can read
; another bank, so the kernel moves the bytes; what they MEAN
; (validate, join, truncate, fall back) is ps's job -- the
; flat image has 9 B of ratchet slack, not a validator.
b1_pstat:
        lda    #3 ;slot index + buffer pointer
        jsr    K_PCPI_CALLPARM
        bcc    @L3946
        rts    
@L3946:
        lda    K_PRC_PARM+0
;-- err   PCB_COUNT/$41
        and    #$3F
        tax    
        cmp    #K_PCB_COUNT
        bcs    @L39A4
        lda    K_PRC_PARM+1 ;stash the buffer first, in
        sta    K_BC_DSTADDR ;  BankCopy's own cell: PCB
        lda    K_PRC_PARM+2 ;  reads flip banks
        sta    K_BC_DSTADDR+1
        txa    
        jsr    K_PCB_PTR_FOR
        jsr    K_PCB_BANK0 ;A2-1090: the flat $C073 bracket helper
        lda    #K_PCB_PID
        ldx    #7 ;PID..EXITSTAT, one read
        jsr    K_PCB_RD_FIELDS
        lda    K_PCB_SCRATCH+6 ;EXITSTAT closes the
        sta    K_PCB_SCRATCH+5 ;  gap SAVEDSP leaves
        jsr    K_PRC_SEL_CRBNK
        sta    K_BC_DSTBANK
        lda    #K_BC_KIND_BANK
        sta    K_BC_DSTKIND
        sta    K_BC_SRCKIND
        lda    K_PCB_SCRATCH+3 ;BANK: mode 1's source (and
        sta    K_BC_SRCBANK ;  ignored for a MAIN source)
        stz    K_BC_LEN+1
        lda    K_PRC_PARM+0
        and    #$C0
        bne    @L39A9
        lda    #K_BC_KIND_MAIN
        sta    K_BC_SRCKIND
        lda    #<K_PCB_SCRATCH
        sta    K_BC_SRCADDR
        lda    #>K_PCB_SCRATCH
        sta    K_BC_SRCADDR+1
        lda    #K_PSTAT_LEN
        sta    K_BC_LEN
        bra    @L39E6
@L39A4:
        lda    #K_ERR_INVAL
        jmp    K_PRC_FAIL_A
@L39A9:
        ldx    K_PCB_SCRATCH+1 ;STATE
        beq    @L39A4 ;unused slot
        cmp    #$40
        bne    @L39C6
        stz    K_BC_SRCADDR
        lda    #>K_PRC_LOWFREE
        sta    K_BC_SRCADDR+1
        lda    #<K_PSTAT_BLK
        sta    K_BC_LEN
        lda    #>K_PSTAT_BLK
        sta    K_BC_LEN+1
        bra    @L39E6
@L39C6:
        lda    K_BC_SRCBANK
        jsr    K_LZ_FIND_BNK ;X = slot
        bcs    @L39A4 ;untagged: ps prints `?`
        stz    K_BC_SRCBANK ;the annex holds the tags
        txa    
        jsr    K_LZ_ENT_ADDR
        lda    K_LZ_ENTADR
        sta    K_BC_SRCADDR
        lda    K_LZ_ENTADR+1
        sta    K_BC_SRCADDR+1
        lda    #K_LZ_PTH_SIZE
        sta    K_BC_LEN
@L39E6:
        jsr    K_BankCopy
        lda    K_BC_ERR
        bne    @L39A4
        jmp    K_PRC_RET_OK0
