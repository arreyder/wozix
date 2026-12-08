/* bank59_entry.c -- pinned Bank-59 VFS entry + static state (A2-555/A2-557).
 *
 * The ca65 trampoline maps Aux Bank 59 and JSRs the pinned $0200 vector
 * (bank59_entry), which runs one request through mx_vfs_dispatch. All VFS state
 * is static (zero malloc): one mx_vfs_state_t (mx_fs_t with its 4 KiB zone cache
 * + 32 x 8 B fd table) plus the 32-byte $00-$1F save area the trampoline uses.
 *
 * Cross-bank (A2-557): while Bank 59 is mapped, guest Main-RAM addresses cannot
 * be dereferenced. The 16-byte mailbox lives in `bank59_mbox` (pinned .noinit,
 * address in the map): the trampoline copies Main $BF10-$BF1F into it before
 * the downcall and back after. Guest paths/data buffers go through the
 * copy_in/copy_out hooks.
 *
 * The block and copy hooks are the Main-RAM SmartPort/upcall stubs (spec
 * section 2.2); placeholders here keep the image self-contained so the linked
 * size is measurable now.
 */
#include <stdint.h>

#include "bank59_abi.h"
#include "vfs_disp.h"

/* Fixed ABI page (A2-561): constant addresses so the ca65 trampoline can
 * hard-code them. bank59_mbox holds the copy of Main $BF10-$BF1F; the
 * trampoline copies in before the downcall and back after. Both live in
 * NOLOAD sections placed at fixed addresses by bank59.ld, never zeroed by the
 * C runtime. */
__attribute__((section(".bank59_mbox"), used))
mx_mbox_t bank59_mbox;
__attribute__((section(".bank59_zpsave"), used))
uint8_t bank59_zp_save[32];

/* Bank-59 resident VFS state. */
static mx_vfs_state_t g_vfs;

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

/* Cross-bank copy hooks (Main <-> Bank 59); replaced by the Main-RAM stub. */
int bank59_copy_in(void *ctx, void *dst, uint16_t src, uint16_t len)
{
    (void)ctx;
    (void)dst;
    (void)src;
    (void)len;
    return -1;
}
int bank59_copy_out(void *ctx, uint16_t dst, const void *src, uint16_t len)
{
    (void)ctx;
    (void)dst;
    (void)src;
    (void)len;
    return -1;
}

static void bank59_vfs_init(void)
{
    mx_vfs_init(&g_vfs);
    mx_vfs_set_transport(&g_vfs, bank59_read_blk512, bank59_write_blk512, (void *)0);
    mx_vfs_set_copy(&g_vfs, bank59_copy_in, bank59_copy_out, (void *)0);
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
    /* The trampoline has copied Main $BF10-$BF1F into bank59_mbox. */
    mx_vfs_dispatch(&g_vfs, &bank59_mbox);
}
