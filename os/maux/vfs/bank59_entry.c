/* bank59_entry.c -- pinned Bank-59 VFS entry + static state (A2-555).
 *
 * The ca65 trampoline maps Aux Bank 59 and JSRs the pinned $0200 vector
 * (bank59_entry), which runs one request from the fixed 16-byte mailbox at
 * $BF10-$BF1F through mx_vfs_dispatch. All VFS state is static (zero malloc):
 * one mx_vfs_state_t (mx_fs_t with its 4 KiB zone cache + 32 x 8 B fd table)
 * plus the 32-byte $00-$1F save area the trampoline uses.
 *
 * The read/write transport hooks are the Main-RAM SmartPort upcall stubs
 * (spec section 2.2); placeholders here keep the image self-contained so the
 * linked size is measurable now.
 */
#include <stdint.h>

#include "vfs_disp.h"

#define BANK59_MBOX_ADDR 0xBF10u

/* Bank-59 resident VFS state. */
static mx_vfs_state_t g_vfs;

/* $00-$1F imaginary-register save area (spec section 1.1). */
uint8_t bank59_zp_save[32];

/* SmartPort upcall transport (installed by the Main-RAM stub at integration). */
int bank59_read_blk512(void *ctx, uint32_t blk, uint8_t *buf)
{
    (void)ctx;
    (void)blk;
    (void)buf;
    return -1;
}
int bank59_write_blk512(void *ctx, uint32_t blk, const uint8_t *buf)
{
    (void)ctx;
    (void)blk;
    (void)buf;
    return -1;
}

static void bank59_vfs_init(void)
{
    mx_vfs_init(&g_vfs);
    mx_vfs_set_transport(&g_vfs, bank59_read_blk512, bank59_write_blk512, (void *)0);
}

/* Pinned at $0200 by bank59.ld (.bank59_entry is placed first). The stub
 * initialises the llvm-mos software stack pointer (__rc0/__rc1 = __stack)
 * before any C frame is built, then enters the C body. */
__asm__(
    ".section .bank59_entry,\"ax\",@progbits\n"
    ".globl bank59_entry\n"
    "bank59_entry:\n"
    "\tjsr __do_init_stack\n"
    "\tjmp __bank59_run\n"
    ".text\n");

void __bank59_run(void)
{
    static uint8_t ready;
    if (!ready) {
        bank59_vfs_init();
        ready = 1;
    }
    mx_vfs_dispatch(&g_vfs, (mx_mbox_t *)(uintptr_t)BANK59_MBOX_ADDR);
}
