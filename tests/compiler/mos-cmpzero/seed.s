# Only the LLVM-MOS ABI has __rc21. These wrappers save and restore it.
# A/X pass the same 16-bit value to check and back to the caller.
.section .text.seed0,"ax"
.globl seed0
seed0:
    ldy __rc21
    phy
    ldy #0
    bra seeded

.section .text.seed3,"ax"
.globl seed3
seed3:
    ldy __rc21
    phy
    ldy #3
seeded:
    sty __rc21
    jsr check
    ply
    sty __rc21
    rts

.section .text.observe,"ax"
.globl observe
observe:
    inc observed
    rts
