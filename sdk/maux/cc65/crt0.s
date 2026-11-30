; crt0 for cc65 programs on maux (maux 1.0 process ABI, docs/SYSCALL.md
; items 11 and 13 in the maux tree):
;   entry at $0800 (LOAD_BASE), S = $FF, A = X = Y = 0, I clear
;   ARGC at $0200, ARGV pointers at $0201 (argc x 2 bytes, then envc and
;   envp), strings in the process's $0300+ area: high-bit ASCII, NUL-ended.
; The C stack grows down from $BF00; exit goes through SYS_EXIT.

        .export         _exit
        .export         startup
        .export         __STARTUP__ : absolute = 1
        .import         zerobss, callmain, initlib, donelib
        .import         exit
        .import         __MAIN_START__, __MAIN_SIZE__, __STACKSIZE__
        .include        "zeropage.inc"

        .segment        "STARTUP"

startup:
        cld
        lda     #<(__MAIN_START__ + __MAIN_SIZE__ + __STACKSIZE__)
        ldx     #>(__MAIN_START__ + __MAIN_SIZE__ + __STACKSIZE__)
        sta     c_sp
        stx     c_sp+1
        jsr     zerobss
        jsr     initlib
        jsr     callmain
_exit:  pha
        jsr     donelib
        pla
        jmp     exit
