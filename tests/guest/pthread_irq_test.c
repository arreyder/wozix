/* pthread_irq_test.c - A2-3978 KERN-01 proof driver (65C02, a2emu65).
 *
 * Sets up two hand-built TCBs (cur hw_sp=$F0 shallow, next hw_sp=$40
 * deep, so next->hw_sp < cur->hw_sp), plants a fake RTS frame in
 * next's slice image pointing at the asm verify stub, then enters
 * _pthread_switch_asm() with the live hardware SP set to $F0 and
 * interrupts enabled (CLI; reset starts with I=1). Control never
 * returns to C: the restored RTS lands in verify_stub, which checks
 * the restored page-1 slice above $0142, the rc20..rc31 spill, and
 * the soft SP (__rc0/__rc1), writes $A5 (pass) or $EE (fail) to
 * $0400, and spins. The IRQ stub pushes/pulls A/X/Y like a kernel
 * IRQ frame and increments the $0401 fired counter; the runner
 * (run_pthread_irq_test.py) injects an IRQ at every cycle from the
 * switch entry through the verify-stub entry, requires $0401 >= 1
 * on every injected run, and $0401 == 0 on the no-IRQ baseline.
 */
#include <stdint.h>

extern void _pthread_switch_asm(void);
extern void _irq_enter_switch(void) __attribute__((noreturn));
extern void *_pthread_switch_cur;
extern void *_pthread_switch_next;
extern char _irq_stub;
extern char _irq_verify_stub;

static uint8_t cur_tcb[32];
static uint8_t next_tcb[32];
static uint8_t cur_slice[256];
static uint8_t next_slice[256];

static void put16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* Verify stub in asm: checks restored state without relying on any
 * C calling convention (arrived via RTS, not JSR). */
asm(
    ".globl _irq_verify_stub\n"
    "_irq_verify_stub:\n"
    "        ldy #$43\n"                  /* skip fake-frame bytes $41/$42 */
    ".Lv1:   tya\n"
    "        eor #$5A\n"
    "        cmp $0100,y\n"
    "        bne .Lbad\n"
    "        iny\n"
    "        bne .Lv1\n"
    "        ldx #0\n"
    ".Lv2:   txa\n"
    "        clc\n"
    "        adc #$80\n"
    "        cmp __rc20,x\n"
    "        bne .Lbad\n"
    "        inx\n"
    "        cpx #12\n"
    "        bne .Lv2\n"
    "        lda __rc0\n"
    "        cmp #$34\n"
    "        bne .Lbad\n"
    "        lda __rc1\n"
    "        cmp #$12\n"
    "        bne .Lbad\n"
    "        lda #$A5\n"
    "        sta $0400\n"
    "        jmp .Ldone\n"
    ".Lbad:  lda #$EE\n"
    "        sta $0400\n"
    ".Ldone: jmp .Ldone\n");

/* IRQ entry stub: save A/X/Y like the kernel IRQ prologue, count the
 * delivered IRQ at $0401, restore registers and RTI. Pushes/pulls
 * strictly below the live SP. */
asm(
    ".globl _irq_stub\n"
    "_irq_stub:\n"
    "        pha\n"
    "        txa\n"
    "        pha\n"
    "        tya\n"
    "        pha\n"
    "        inc $0401\n"
    "        pla\n"
    "        tay\n"
    "        pla\n"
    "        tax\n"
    "        pla\n"
    "        rti\n");

/* Entry shim: install the cur hw_sp ($F0) in the live hardware SP and
 * jump into the switch, so cur's stack is really shallower than
 * next's $40. Never returns: the switch's RTS lands in verify_stub. */
asm(
    ".globl _irq_enter_switch\n"
    "_irq_enter_switch:\n"
    "        ldx #$F0\n"
    "        txs\n"
    "        jmp _pthread_switch_asm\n");

int main(void)
{
    volatile uint8_t *page1 = (volatile uint8_t *)0x0100;
    volatile uint8_t *res = (volatile uint8_t *)0x0400;
    volatile uint8_t *irq_count = (volatile uint8_t *)0x0401;
    volatile uint16_t *vec = (volatile uint16_t *)0xFFFE;
    unsigned i;
    unsigned verify = (unsigned)(void *)&_irq_verify_stub;

    *vec = (uint16_t)(unsigned)(void *)&_irq_stub;
    *res = 0;
    *irq_count = 0;
    asm volatile("cli" ::: "memory");  /* enable IRQs well before the switch */

    for (i = 0; i < 256; i++) {
        page1[i] = 0x77;
        cur_slice[i] = (uint8_t)(i ^ 0x33u);
        next_slice[i] = (uint8_t)(i ^ 0x5Au);
    }
    /* Fake RTS frame for next: return addr at SP+1/SP+2 ($41/$42). */
    next_slice[0x41] = (uint8_t)(verify - 1);
    next_slice[0x42] = (uint8_t)((verify - 1) >> 8);

    for (i = 0; i < 32; i++) {
        cur_tcb[i] = 0;
        next_tcb[i] = 0;
    }
    cur_tcb[0] = 0xF0;              /* cur hw_sp (shallow) */
    cur_tcb[1] = 0x11;
    cur_tcb[2] = 0x22;
    put16(cur_tcb + 14, (unsigned)(void *)cur_slice);
    next_tcb[0] = 0x40;             /* next hw_sp (deep): 0x40 < 0xF0 */
    next_tcb[1] = 0x34;
    next_tcb[2] = 0x12;
    put16(next_tcb + 14, (unsigned)(void *)next_slice);
    for (i = 0; i < 12; i++) {
        cur_tcb[16 + i] = (uint8_t)(0x40u + i);
        next_tcb[16 + i] = (uint8_t)(0x80u + i);
    }

    _pthread_switch_cur = (void *)cur_tcb;
    _pthread_switch_next = (void *)next_tcb;
    _irq_enter_switch();            /* SP=$F0, then switch; never returns */
    for (;;)
        ;
}
