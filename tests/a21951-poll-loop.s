* a21951-poll-loop.s -- A2-1951 red-first HOST regression for the
* `timeout` poll-loop fix, run in a2emu65 (see
* scripts/check-a21951-timeout-poll.py).
*
* The `timeout` watchdog polls SC_WAITJOB(WJ_NOHANG) for a child that
* does not exit, against a tick deadline.  The pre-patch loop polled
* back to back; the A2-1951 loop blocks on SC_SLPUNTIL for TO_NAPSTEP
* ticks between polls.  This harness executes BOTH loop shapes -- the
* real instruction sequences, against stub syscalls -- in the SAME
* binary, selected by a byte at $07FF (0 = old, 1 = napped), and writes
* its counters to $0900 for the runner to dump.
*
* The stub clock models the guest cost that made the old loop hurt:
* every SAMPLE call (one SYS_TICK round) advances NOW by 1 unit while
* the loop is inside it -- i.e. the child gets that much CPU per poll
* round -- and one SC_SLPUNTIL stub advances NOW by TO_NAPSTEP ticks
* (the block).  NOW is in 32nds of a tick (NAPSTEP*32 = 4*32 = 128
* units), TGT is an 8-second child: 480 ticks = 15360 units.  The old
* shape therefore issues ~one poll per unit, the new one ~one poll per
* nap; the runner asserts the new bound (polls <= TGT/(NAPSTEP*32)+4)
* and requires the OLD run to violate that same bound -- red first,
* green after, in one command.
*
* Not a cycle-accuracy test of the poll body (the stubs are ~10
* cycles); it is the poll-COUNT property, on the real loop/check
* sequence, that the nap fix changes.

            org   $0800

MAGIC_V     equ   $A5
TICKS_HZ    equ   60
CHILD_S     equ   8                 ;simulated child: 8 s of CPU
TGT         equ   CHILD_S*TICKS_HZ*32 ;15360 units = 480 ticks
NAPSTEP     equ   4                 ;TO_NAPSTEP, ticks
SEL         equ   $07FF
RESULTS     equ   $0900
SEL_P       equ   RESULTS+1
POLLS       equ   RESULTS+2
NAPS        equ   RESULTS+4
NOW         equ   RESULTS+6
TICKBUF     equ   RESULTS+8

ENTRY       lda   #MAGIC_V
            sta   RESULTS
            lda   SEL
            sta   SEL_P
            stz   POLLS
            stz   POLLS+1
            stz   NAPS
            stz   NAPS+1
            stz   NOW
            stz   NOW+1
            stz   TICKBUF
            stz   TICKBUF+1
            stz   TICKBUF+2
            stz   TICKBUF+3
            stz   TICKBUF+4
            lda   SEL
            beq   OLDLOOP
            jmp   NLOOP
            jmp   HLT

*-- the pre-patch shape: poll, sample, deadline check, poll again
OLDLOOP     jsr   STUB_WJ
            jsr   SAMPLE
            jsr   CHECK
            bcc   OLDLOOP
            jmp   DONE

*-- the A2-1951 shape: poll, sample, deadline check, TO_NAP (its own
*-- sample + the block), poll again.  SC_SLPUNTIL is TO_NAP's call.
NLOOP       jsr   STUB_WJ
            jsr   SAMPLE
            jsr   CHECK
            bcs   DONE
            jsr   SAMPLE
            jsr   SC_SLPUNTIL
            jmp   NLOOP

DONE        jmp   HLT

*---------------------------------------------------------------
* STUB_WJ -- SC_WAITJOB(WJ_NOHANG): count the poll, never ready.
*---------------------------------------------------------------
STUB_WJ     inc   POLLS
            bne   :p1
            inc   POLLS+1
:p1         lda   #0
            clc
            rts

*---------------------------------------------------------------
* SAMPLE -- one SYS_TICK round: +1 unit of child progress, read it.
*---------------------------------------------------------------
SAMPLE      inc   NOW
            bne   :s1
            inc   NOW+1
:s1         lda   NOW
            sta   TICKBUF+1
            lda   NOW+1
            sta   TICKBUF+2
            stz   TICKBUF+3
            stz   TICKBUF+4
            lda   #1
            sta   TICKBUF
            rts

*---------------------------------------------------------------
* SC_SLPUNTIL -- the block: count the nap, advance NOW a step.
*---------------------------------------------------------------
SC_SLPUNTIL inc   NAPS
            bne   :n1
            inc   NAPS+1
:n1         clc
            lda   NOW
            adc   #NAPSTEP*32
            sta   NOW
            lda   NOW+1
            adc   #0
            sta   NOW+1
            clc
            rts

*---------------------------------------------------------------
* CHECK -- carry SET when NOW has reached TGT (16-bit compare).
*---------------------------------------------------------------
CHECK       lda   NOW+1
            cmp   #>TGT
            bcc   :no
            bne   :yes
            lda   NOW
            cmp   #<TGT
            bcc   :no
:yes        sec
            rts
:no         clc
            rts

*-- fixed halt address for the runner's --halt-pc.
            org   $08F0
HLT         jmp   HLT

            dsk   a21951-poll-loop.bin
            typ   $06
