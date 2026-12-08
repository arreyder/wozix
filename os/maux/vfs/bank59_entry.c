/* bank59_entry.c -- pinned Bank-59 VFS entry + static state (A2-555/A2-557;
 * A2-577 binds the A2-568 no-Language-Card stubs).
 *
 * The ca65 trampoline maps Aux Bank 59 and JSRs the pinned $0200 vector
 * (bank59_entry), which runs one request through mx_vfs_dispatch. All VFS state
 * is static (zero malloc): one mx_vfs_state_t (mx_fs_t with its 4 KiB zone cache
 * + 32 x 8 B fd table) plus the 32-byte $00-$1F save area.
 *
 * Cross-bank (A2-557/A2-577): while Bank 59 is mapped, guest Main-RAM addresses
 * cannot be dereferenced. The mailbox lives in `bank59_mbox` (pinned .noinit at
 * $B7F0). The A2-568 stubs (b59stub.s) do every Main access through page 1, so
 * the copy-in/copy-out of Main $BF10-$BF1F now happens *inside* Bank 59 via
 * b59_copy_in/b59_copy_out -- the trampoline no longer performs it.
 *
 * The $0200 vector is a 3-byte `jmp bank59_body` so that $0208 stays free for
 * the page-1 code template (.bank59_p1tpl, see bank59.ld). bank59_body saves
 * the caller's $00-$1F into bank59_zp_save (unrolled), initialises the
 * llvm-mos software stack, runs the request and restores $00-$1F.
 *
 * Bank-59 C must never enable interrupts: the maux ISR cannot survive an aux
 * mapping. The stubs' page-1 gaps (which run Main-mapped) are the only
 * interrupt windows; vfs_call guarantees 80STORE is off for the downcall.
 */
#include <stdint.h>

#include "bank59_abi.h"
#include "vfs_disp.h"

/* Fixed ABI page (A2-561): constant addresses so the ca65 trampoline can
 * hard-code them. bank59_mbox holds the copy of Main $BF10-$BF1F; the stubs
 * copy it in before dispatch and back after. Both live in NOLOAD sections
 * placed at fixed addresses by bank59.ld, never zeroed by the C runtime. */
__attribute__((section(".bank59_mbox"), used))
mx_mbox_t bank59_mbox;
__attribute__((section(".bank59_zpsave"), used))
uint8_t bank59_zp_save[32];

/* Bank-59 resident VFS state. */
static mx_vfs_state_t g_vfs;

/* b59stub.s (llvm-mos C ABI): every Main access goes through page 1. */
extern int b59_copy_in(void *ctx, void *dst, uint16_t guest_src, uint16_t len);
extern int b59_copy_out(void *ctx, uint16_t guest_dst, const void *src, uint16_t len);
extern int b59_read_blk512(void *ctx, uint32_t blk, uint8_t *buf);
extern int b59_write_blk512(void *ctx, uint32_t blk, const uint8_t *buf);

static void bank59_vfs_init(void)
{
    mx_vfs_init(&g_vfs);
    mx_vfs_set_transport(&g_vfs, b59_read_blk512, b59_write_blk512, (void *)0);
    mx_vfs_set_copy(&g_vfs, b59_copy_in, b59_copy_out, (void *)0);
}

/* The dispatcher's translated error byte (0 = OK), read back by the pinned
 * entry after __bank59_run returns so it can reach the caller in A with
 * carry set, per docs/architecture/minix-v2-phase4-cutover-abi.md section 2
 * ("carry set/clear + A = translated error byte"). It lives in a static
 * because the entry's $00-$1F restore loop clobbers A. */
uint8_t __bank59_ret;

void __bank59_run(void)
{
    static uint8_t ready;
    uint8_t e;
    if (!ready) {
        bank59_vfs_init();
        ready = 1;
    }
    if (b59_copy_in((void *)0, &bank59_mbox, 0xBF10u, 16u) != 0)
        return;                     /* mailbox unreachable: leave Main as is */
    e = mx_vfs_dispatch(&g_vfs, &bank59_mbox);
    (void)b59_copy_out((void *)0, 0xBF10u, &bank59_mbox, 16u);
    __bank59_ret = e;               /* A2-580: ABI section 2 error byte */
}

/* Pinned $0200 vector: 3-byte jmp to the body, then save $00-$1F (the
 * caller's rc0..rc31, Main ZP), set up the C stack, run, restore $00-$1F.
 * The 3-byte vector keeps $0208 free for the page-1 template. */
__asm__(
    ".section .bank59_entry,\"ax\",@progbits\n"
    ".globl bank59_entry\n"
    "bank59_entry:\n"
    "\tjmp bank59_body\n"
    ".text\n"
    "bank59_body:\n"
    "\t.set i, 0\n"
    "\t.rept 32\n"
    "\tlda i\n"
    "\tsta bank59_zp_save+i\n"
    "\t.set i, i+1\n"
    "\t.endr\n"
    "\tjsr __do_init_stack\n"
    "\tjsr __bank59_run\n"
    "\tlda __bank59_ret\n"
    "\tpha\n"
    "\t.set i, 0\n"
    "\t.rept 32\n"
    "\tlda bank59_zp_save+i\n"
    "\tsta i\n"
    "\t.set i, i+1\n"
    "\t.endr\n"
    "\tpla\n"
    "\tcmp #0\n"
    "\tbeq 1f\n"
    "\tsec\n"
    "1:\trts\n");
