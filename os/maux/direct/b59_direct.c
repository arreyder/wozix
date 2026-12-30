/* b59_direct.c -- the VFS bank of the ProDOS-free kernel (A2-879): pdos.c
 * behind the pinned Bank-59 entry. Same entry contract as bank59_entry.c:
 * the 16-byte request is at Main $BF10, the result comes back in A, carry set
 * if it is not zero.
 *
 *   mailbox [0] command   [1] boot slot (PD_MOUNT only)   [2..3] parms
 *           [4] caller pid  [5..6] its uid  [7] its gid   (A2-893)
 */
#include <stdint.h>

#include "bank59_abi.h"
#include "pdos.h"

__attribute__((section(".bank59_mbox"), used))
uint8_t bank59_mbox[16];
__attribute__((section(".bank59_zpsave"), used))
uint8_t bank59_zp_save[32];

extern int b59_copy_in(void *ctx, void *dst, uint16_t guest_src, uint16_t len);
extern int b59_copy_out(void *ctx, uint16_t guest_dst, const void *src, uint16_t len);
extern int b59_read_blk512(void *ctx, uint32_t blk, uint8_t *buf);
extern int b59_write_blk512(void *ctx, uint32_t blk, const uint8_t *buf);

int pd_cin(void *dst, uint16_t src, uint16_t len)
{
    return b59_copy_in((void *)0, dst, src, len);
}

int pd_cout(uint16_t dst, const void *src, uint16_t len)
{
    if (src == PD_IN_XFER)              /* A2-2134: pd_zone_src put it there */
        return 0;
    return b59_copy_out((void *)0, dst, src, len);
}

uint8_t __bank59_ret;

void __bank59_run(void)
{
    if (b59_copy_in((void *)0, bank59_mbox, 0xBF10u, 16u) != 0)
        return;
    if (bank59_mbox[0] == PD_MOUNT) {
        pd_init(b59_read_blk512, b59_write_blk512);
        pd.slot = bank59_mbox[1];
    }
    /* [4] the caller's pid, [5..6] its uid, [7] its gid: from the glue */
    pd_who(bank59_mbox[4],
           (uint16_t)(bank59_mbox[5] | bank59_mbox[6] << 8), bank59_mbox[7]);
    __bank59_ret = pd_call(bank59_mbox[0],
                           (uint16_t)(bank59_mbox[2] | bank59_mbox[3] << 8));
}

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
    "\tlda #mos16lo(__stack)\n"
    "\tsta __rc0\n"
    "\tlda #mos16hi(__stack)\n"
    "\tsta __rc1\n"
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
