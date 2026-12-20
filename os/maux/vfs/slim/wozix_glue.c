/* wozix_glue.c -- see wozix_glue.h. Softswitch conventions follow the
 * production kernel (os/maux/direct): writes to $C008 (ALTZP off) /
 * $C009 (on), $C002/$C003 (RAMRD main/aux), $C004/$C005 (RAMWRT),
 * $C073 BANKSEL; state readback via $C016 RDALTZP bit 7. */
#include <string.h>

#include "wozix_glue.h"
#ifdef WOZ_SP_KERNEL
#include "wozbind.h" /* WOZ_SP_* / WOZ_BLOCKS from the builder (A2-1159) */
#endif

#define SW_BANKSEL (*(volatile uint8_t *)0xC073)
#define SW_ALTZP_ON (*(volatile uint8_t *)0xC009)
#define SW_ALTZP_OFF (*(volatile uint8_t *)0xC008)
#define SW_RAMRD_MAIN (*(volatile uint8_t *)0xC002)
#define SW_RAMRD_AUX (*(volatile uint8_t *)0xC003)
#define SW_RAMWRT_MAIN (*(volatile uint8_t *)0xC004)
#define SW_RAMWRT_AUX (*(volatile uint8_t *)0xC005)
#define SW_RDALTZP (*(volatile uint8_t *)0xC016)

static int wz_sp_rw(void *ctx, uint16_t blk, uint8_t *buf, uint8_t cmd);

/* Hand asm (A2-1159 arena/bank1 reclaim): the C body's imaginary-
 * register shuffling cost 207 B; this is the same code in ~85 B.
 * ABI (LLVM-MOS, verified in callee disassembly): ctx $02/$03,
 * blk in A/X, buf $04/$05, cmd $06. __call_indir is jmp ($12/$13)
 * with fn ptr value in $12/$13, args $02+ (sp_ctx, param),
 * $14=1; int result returns in A. Temps $0D-$13 are scratch. */
__asm__(
    ".section .text.wz_sp_rw,\"ax\",@progbits\n"
    ".globl wz_sp_rw\n"
    "wz_sp_rw:\n"
    "\tsta $11\n\tstx $12\n"
    "\tlda $14\n\tpha\n"
    "\tlda $04\n\tsta $0D\n"
    "\tlda $05\n\tsta $0E\n"
    "\tlda $06\n\tsta $10\n"
    "\tlda $03\n\tora $02\n\tbeq wz_sp_fail\n"
    "\tldy #0\n"
    "\tlda ($02),y\n\tsta $13\n"
    "\tiny\n"
    "\tlda ($02),y\n\tsta $0F\n"
    "\tora $13\n\tbeq wz_sp_fail\n"
    "\tlda $02\n\tclc\n\tadc #6\n\tsta $04\n"
    "\tlda $03\n\tadc #0\n\tsta $05\n"
    "\tldy #0\n\tlda $10\n\tsta ($04),y\n"
    "\tldy #5\n\tlda ($02),y\n"
    "\tldy #1\n\tsta ($04),y\n"
    "\tlda $0D\n\tldy #2\n\tsta ($04),y\n"
    "\tlda $0E\n\tiny\n\tsta ($04),y\n"
    "\tlda $11\n\tiny\n\tsta ($04),y\n"
    "\tlda $12\n\tiny\n\tsta ($04),y\n"
    "\tlda #1\n\tiny\n\tsta ($04),y\n"
    "\tlda #0\n\tiny\n\tsta ($04),y\n"
    "\tldy #3\n\tlda ($02),y\n\tsta $12\n"
    "\tldy #2\n\tlda ($02),y\n\tsta $02\n"
    "\tlda $12\n\tsta $03\n"
    "\tlda $13\n\tsta $12\n"
    "\tlda $0F\n\tsta $13\n"
    "\tldx #1\n\tstx $14\n"
    "\tjsr __call_indir\n"
    "\tcmp #0\n\tbeq wz_sp_ok\n"
    "wz_sp_fail:\n"
    "\tpla\n\tsta $14\n"
    "\tlda #$FF\n\ttax\n\trts\n"
    "wz_sp_ok:\n"
    "\tpla\n\tsta $14\n"
    "\tlda #0\n\ttax\n\trts\n"
    ".text\n");

__attribute__((noinline)) int wz_blk_rd(void *ctx, uint16_t blk512, uint8_t *buf512)
{
    return wz_sp_rw(ctx, blk512, buf512, WZ_SP_READ);
}

__attribute__((noinline)) int wz_blk_wr(void *ctx, uint16_t blk512, const uint8_t *buf512)
{
    return wz_sp_rw(ctx, blk512, (uint8_t *)(uintptr_t)buf512, WZ_SP_WRITE);
}

/* Arguments for wz_copy_aux, filled by C before any bank switch and
 * read by the asm (and only there) after switching. The struct lives in
 * ordinary bss -- LC-high in real placements -- so reads are safe in
 * every bank view. Clobbers ZP $20-$27 as scratch (above the imaginary
 * registers $00-$1F, below kernel ZP $D0-$FF); callers must not keep
 * live state there across aux copies. */
typedef struct {
    uint16_t addr;
    uint8_t *buf;
    uint32_t len;
    uint8_t saved_altzp;
    uint8_t is_write;
    uint8_t bank;
} wz_args_t;
__attribute__((section(".wzargs"))) wz_args_t wz_args;
uint8_t wz_sav[10]; /* aux $20-$29 saved/restored by wz_copy_aux */
void wz_copy_aux(void);
void (*wz_copy_fn)(void) = wz_copy_aux; /* harness may redirect to the $C800 copy */

/* Bank-switched copy, asm because ALTZP invalidates the C calling
 * convention (args in ZP imaginary registers, stack page view) the
 * instant it flips. Discipline: C fills wz_args under the caller's
 * mapping; asm switches BANKSEL/RAMRD|RAMWRT/ALTZP, reloads its
 * pointers from wz_args (LC-safe), copies in 256-byte chunks, then
 * restores ALTZP (from saved_altzp), RAMRD/RAMWRT (main) and BANKSEL
 * before RTS, so the C caller's frame/stack view is unchanged. */
__asm__(
    ".section .wzcopy,\"ax\",@progbits\n"
    ".globl wz_copy_aux\n"
    "wz_copy_aux:\n"
    "\tlda wz_args+10\n\tsta $C073\n"
    "\tlda #0\n\tsta $C009\n"
    "\tldx #0\n"
    "wzc_sav:\tlda $20,x\n\tsta wz_sav,x\n\tinx\n\tcpx #10\n\tbne wzc_sav\n"
    "\tlda wz_args+0\n\tsta $20\n\tlda wz_args+1\n\tsta $21\n"
    "\tlda wz_args+2\n\tsta $22\n\tlda wz_args+3\n\tsta $23\n"
    "\tlda wz_args+4\n\tsta $24\n\tlda wz_args+5\n\tsta $25\n"
    "\tlda wz_args+6\n\tsta $26\n\tlda wz_args+7\n\tsta $27\n"
    "\tlda wz_args+9\n\tsta $29\n\tbeq wzc_rd_dir\n"
    "\tlda #0\n\tsta $C005\n\tsta $C002\n\tbra wzc_loop\n"
    "wzc_rd_dir:\tlda #0\n\tsta $C003\n\tsta $C004\n"
    "wzc_loop:\n"
    "\tlda $24\n\tora $25\n\tora $26\n\tora $27\n\tbne wzc_notdone\n\tjmp wzc_restore\n"
    "wzc_notdone:\n"
    "\tlda $25\n\tora $26\n\tora $27\n\tbne wzc_full\n"
    "\tlda $24\n\tsta $28\n\tbra wzc_copy\n"
    "wzc_full:\tlda #0\n\tsta $28\n"
    "wzc_copy:\tldy #0\n"
    "\tlda $29\n\tbeq wzc_rd_loop\n"
    "wzc_wr_loop:\tlda ($22),y\n\tsta ($20),y\n\tiny\n\tcpy $28\n\tbne wzc_wr_loop\n\tbra wzc_adv\n"
    "wzc_rd_loop:\tlda ($20),y\n\tsta ($22),y\n\tiny\n\tcpy $28\n\tbne wzc_rd_loop\n"
    "wzc_adv:\tlda $28\n\tbne wzc_adv_part\n"
    "\tinc $21\n\tinc $23\n\tbra wzc_sub\n"
    "wzc_adv_part:\tlda $20\n\tclc\n\tadc $28\n\tsta $20\n\tbcc wzc_adv2\n\tinc $21\n"
    "wzc_adv2:\tlda $22\n\tclc\n\tadc $28\n\tsta $22\n\tbcc wzc_sub\n\tinc $23\n"
    "wzc_sub:\tsec\n"
    "\tlda $24\n\tsbc $28\n\tsta $24\n"
    "\tlda $25\n\tsbc #0\n\tsta $25\n"
    "\tlda $28\n\tbne wzc_sub_hi\n"
    "\tsec\n\tlda $25\n\tsbc #1\n\tsta $25\n"
    "wzc_sub_hi:\tlda $26\n\tsbc #0\n\tsta $26\n"
    "\tlda $27\n\tsbc #0\n\tsta $27\n\tjmp wzc_loop\n"
    "wzc_restore:\tsta $C002\n\tsta $C004\n"
    "\tldx #0\n"
    "wzc_rst:\tlda wz_sav,x\n\tsta $20,x\n\tinx\n\tcpx #10\n\tbne wzc_rst\n"
    "\tsta $C008\n"
    "\tlda wz_args+8\n\tbeq wzc_bank\n\tsta $C009\n"
    "wzc_bank:\tlda wz_args+10\n\tsta $C073\n"
    "\trts\n"
    ".text\n");


/* Self-modifying copy for Aux $0000-$01FF (zero page + stack page):
 * absolute,X loop with runtime-patched operands, no ZP scratch at all,
 * so Page 0/Page 1 contents cannot be clobbered by the copy itself.
 * RAMRD/RAMWRT stay main throughout (ALTZP alone selects the Aux view
 * below $0200), so instruction fetch from Main RAM and wz_args reads
 * are safe. C patches the ld/st operands and the cpx count before
 * each <=256-byte chunk call. Routine must reside in Main RAM. */
__asm__(
    ".section .wzsmc,\"ax\",@progbits\n"
    ".globl wz_copy_zp\n"
    ".globl wz_smc_src\n"
    ".globl wz_smc_dst\n"
    ".globl wz_smc_cmp\n"
    "wz_copy_zp:\n"
    "\tlda wz_args+10\n\tsta $C073\n"
    "\tlda #0\n\tsta $C009\n"
    "\tldx #0\n"
    "wz_copy_zp_loop:\n"
    "\t.byte 0xBD\n"
    "wz_smc_src:\t.word 0\n"
    "\t.byte 0x9D\n"
    "wz_smc_dst:\t.word 0\n"
    "\tinx\n"
    "wz_smc_cmp:\tcpx #0\n"
    "\tbne wz_copy_zp_loop\n"
    "\tsta $C008\n"
    "\tlda wz_args+8\n\tbeq wzc_zp_bank\n\tsta $C009\n"
    "wzc_zp_bank:\tlda wz_args+10\n\tsta $C073\n"
    "\trts\n"
    ".text\n");

extern uint16_t wz_smc_src, wz_smc_dst;
extern char wz_smc_cmp[];
void wz_copy_zp(void);

/* len is u16 here (A2-1159): every production/harness caller copies
 * at most one 512 B block through the ZP window, and 16-bit loop
 * arithmetic is far cheaper than u32 on the 6502. */
void wz_aux_zp_common(void *ctx, uint16_t addr, uint8_t *buf, uint16_t len, uint8_t wr);
/* Hand asm (A2-1159): the C loop cost 314 B in imaginary-register
 * arithmetic; the chunked SMC call is ~90 B. ABI (LLVM-MOS,
 * verified in callee disassembly): ctx $02/$03, addr in A/X,
 * buf $04/$05, len $06/$07, wr $08. Addr saved to $10/$11, chunk
 * to $0C/$0D. wz_args layout: addr+0 buf+2 len+4 saved+8 wr+9
 * bank+10. ALTZP bit: $C016 bit7 -> asl a / rol a / and #1. */
__asm__(
    ".section .text.wz_aux_zp_common,\"ax\",@progbits\n"
    ".globl wz_aux_zp_common\n"
    "wz_aux_zp_common:\n"
    "\tsta $10\n\tstx $11\n"
    "\tlda $C016\n\tasl a\n\trol a\n\tand #1\n\tsta wz_args+8\n"
    "\tlda $08\n\tsta wz_args+9\n"
    "\tlda $03\n\tora $02\n\tbeq wzc_zp_bank0\n"
    "\tldy #4\n\tlda ($02),y\n\tbra wzc_zp_bank1\n"
    "wzc_zp_bank0:\tlda #0\n"
    "wzc_zp_bank1:\tsta wz_args+10\n"
    "wzc_zp_loop:\n"
    "\tlda $06\n\tora $07\n\tbeq wzc_zp_done\n"
    "\tlda $07\n\tbeq wzc_zp_small\n"
    "\tlda #0\n\tsta $0C\n\tlda #1\n\tsta $0D\n"
    "\tbra wzc_zp_setup\n"
    "wzc_zp_small:\n"
    "\tlda $06\n\tsta $0C\n\tlda $07\n\tsta $0D\n"
    "wzc_zp_setup:\n"
    "\tlda $08\n\tbeq wzc_zp_rd\n"
    "\tlda $04\n\tsta wz_smc_src\n\tlda $05\n\tsta wz_smc_src+1\n"
    "\tlda $10\n\tsta wz_smc_dst\n\tlda $11\n\tsta wz_smc_dst+1\n"
    "\tbra wzc_zp_call\n"
    "wzc_zp_rd:\n"
    "\tlda $10\n\tsta wz_smc_src\n\tlda $11\n\tsta wz_smc_src+1\n"
    "\tlda $04\n\tsta wz_smc_dst\n\tlda $05\n\tsta wz_smc_dst+1\n"
    "wzc_zp_call:\n"
    "\tlda $0C\n\tsta wz_smc_cmp+1\n"
    "\tjsr wz_copy_zp\n"
    "\tlda $10\n\tclc\n\tadc $0C\n\tsta $10\n\tlda $11\n\tadc $0D\n\tsta $11\n"
    "\tlda $04\n\tclc\n\tadc $0C\n\tsta $04\n\tlda $05\n\tadc $0D\n\tsta $05\n"
    "\tlda $06\n\tsec\n\tsbc $0C\n\tsta $06\n\tlda $07\n\tsbc $0D\n\tsta $07\n"
    "\tbra wzc_zp_loop\n"
    "wzc_zp_done:\n"
    "\trts\n"
    ".text\n");

/* Production bounce buffer for Aux<->LC staging: must live in Main RAM
 * (the VFS cache in LC hi is invisible while ALTZP is on). 256 B, used in
 * two 256-byte calls per 512-byte block (see wz_aux_common). Placed in
 * the flat segment by wozix.ld (.bss.wz_slab). */
uint8_t wz_slab[256];

static __attribute__((noinline)) void wz_aux_direct(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len, uint8_t wr)
{
    if (addr < 0x0200) {
        /* The asm copy keeps its pointers in Aux ZP $20-$27; a write to
         * Page 0 would overwrite them mid-copy at byte $20. The SMC copy
         * uses absolute,X with patched operands and no ZP scratch. */
        wz_aux_zp_common(ctx, addr, (uint8_t *)(uintptr_t)buf, (uint16_t)len, wr);
        return;
    }
    wz_args.addr = addr;
    wz_args.buf = (uint8_t *)(uintptr_t)buf;
    wz_args.len = len;
    wz_args.saved_altzp = (SW_RDALTZP & 0x80u) != 0;
    wz_args.is_write = wr;
    wz_args.bank = ctx ? ((wz_dev_t *)ctx)->bank : 0;
    wz_copy_fn();
}

/* LC-high bufs (the VFS cache at $E200+) stay visible under ALTZP --
 * ALTZP switches only $0000-$01FF -- so the asm copy serves every buf
 * directly; wz_slab[256] above remains the Main-RAM bounce reserve for
 * firmware transfers that require a Main-RAM buffer. */
static void wz_aux_common(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len, uint8_t wr)
{
    wz_aux_direct(ctx, addr, buf, len, wr);
}

__attribute__((noinline)) void wz_aux_rd(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    wz_aux_common(ctx, addr, buf, len, 0);
}

__attribute__((noinline)) void wz_aux_wr(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len)
{
    wz_aux_common(ctx, addr, buf, len, 1);
}

/* Boot registration (A2-1155): called once from woz_slim_mount in the
 * dedicated /boot/wozix128 boot (BI_KERNEL==2), after global_page has
 * zeroed the global page and before the mount dispatch. Publishes the
 * payload entries into the fixed global-page vectors the kernel hooks
 * read: $BFEC slim mount (mx_mount), $BFEE exec (sw128_store),
 * $BFF0 exit (sw128_load). Mirrors the registration the a2emu65 payload
 * harness performs from its -D defines. Lives in the arena (LC-high,
 * fetch-safe under RAMRD) like the rest of the glue. */
/* sw128_store/sw128_load are declared in swap128.h (via wozix_glue.h);
 * wz_mount/wz_mli are the hand-asm reader in wozix_mli.c (A2-1201). */
void wz_mli(void);
void wz_hook_nop(void);
/* keep the swap engine linked for the HOST harness and the next adapter */
__attribute__((used)) int (*const wz_swap_entries[2])() = {(int (*)())sw128_store, (int (*)())sw128_load};

void wz_boot_register(void)
{
    *(volatile uint16_t *)0xBFEC = (uint16_t)(uintptr_t)wz_mount;
    /* A2-1217: the kernel (patch 0024) jumps through $BFEE on every spawn's
     * GFI and through $BFF0 on EVERY KRN_EXIT with whatever registers it has.
     * Pointing them at the raw C sw128_store/sw128_load (as before) ran the
     * swap engine with garbage arguments and imaginary-register clobbers on
     * each syscall return -- pid 1 came back from its first syscall at a
     * wild address. They are a registered no-op until a real exec/exit
     * adapter exists; non-zero still selects the Wozix-128 paths. */
    *(volatile uint16_t *)0xBFEE = (uint16_t)(uintptr_t)wz_hook_nop;
    *(volatile uint16_t *)0xBFF0 = (uint16_t)(uintptr_t)wz_hook_nop;
    /* A2-1201: the kernel's MLI lane (direct.s dv_send -> vfs_call) calls
     * the page-1 P1_AUXCALL window at $0168. On the dedicated 128K path
     * woz_slim_mount skips vfs_p1_install and there is no Bank-59 VFS, so
     * the window is uninitialised RAM. Install `jmp wz_mli` (A2-1189 had a
     * refuse stub here): the compact RO Minix reader serves GFI/OPEN/READ/
     * CLOSE/EOF/MARK from the reserved page-1 VFS window (below the $0180
     * stack floor). vfs_call jsr's it, so the reader's RTS returns there. */
    {
        volatile uint8_t *p1 = (volatile uint8_t *)(uintptr_t)0x0168;

        p1[0] = 0x4C;   /* jmp wz_mli */
        *(volatile uint16_t *)(p1 + 1) = (uint16_t)(uintptr_t)wz_mli;
    }
    wz_boot_init_sw();
}

/* B1_CALL-style swap callback trampolines (A2-1157). sw128_store runs
 * with LC bank 2 selected; its block callbacks (wz_blk_rd/wr) and aux
 * callbacks (wz_aux_rd/wr) are resident in LC bank 1 in the dedicated
 * layout. Calling them raw would fetch bank-2 bytes at bank-1 VAs.
 * These trampolines live in Main RAM (flat segment, fetch-safe under
 * any LC view), save the current LC view from $C011 (RDLCBNK2), latch
 * bank 1 ($C08B reads), call through, and restore the caller's view. */
#define LC_BANK1_RD (*(volatile uint8_t *)0xC08B)
#define LC_BANK2_RD (*(volatile uint8_t *)0xC083)
#define LC_RD_BANK2 (*(volatile uint8_t *)0xC011)

static __attribute__((noinline)) uint8_t wz_lc_enter_bank1(void)
{
    uint8_t saved = LC_RD_BANK2;
    LC_BANK1_RD;
    LC_BANK1_RD; /* reads throw the switch; second read enables writes */
    return saved;
}

static __attribute__((noinline)) void wz_lc_leave(uint8_t saved)
{
    if (saved & 0x80) {
        LC_BANK2_RD;
        LC_BANK2_RD;
    } else {
        LC_BANK1_RD;
        LC_BANK1_RD;
    }
}

__attribute__((noinline)) int wz_blk_rd_b1(void *ctx, uint16_t blk512, uint8_t *buf512)
{
    uint8_t saved = wz_lc_enter_bank1();
    int rc = wz_blk_rd(ctx, blk512, buf512);
    wz_lc_leave(saved);
    return rc;
}

__attribute__((noinline)) int wz_blk_wr_b1(void *ctx, uint16_t blk512, const uint8_t *buf512)
{
    uint8_t saved = wz_lc_enter_bank1();
    int rc = wz_blk_wr(ctx, blk512, buf512);
    wz_lc_leave(saved);
    return rc;
}

__attribute__((noinline)) void wz_aux_rd_b1(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    uint8_t saved = wz_lc_enter_bank1();
    wz_aux_rd(ctx, addr, buf, len);
    wz_lc_leave(saved);
}

__attribute__((noinline)) void wz_aux_wr_b1(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len)
{
    uint8_t saved = wz_lc_enter_bank1();
    wz_aux_wr(ctx, addr, buf, len);
    wz_lc_leave(saved);
}

/* Production mount wiring (A2-1159): everything below reads the real
 * a2boot boot-info block at $0300. No harness-injected pointers.
 * Kernel-side preconditions the hook already established (direct.s
 * woz_slim_mount): sp_entry/sp_slot cells hold the SmartPort dispatch
 * for BI_SLOT, LC bank 2 RAM is latched, and the `blocks` cell (kernel
 * DATA) holds the device block total from the STATUS probe. */
extern sw128_t wz_sw;
static wz_dev_t wz_dev;
static uint16_t wz_swap_base;   /* BI_SWAP_START low 16 bits (<32 MiB scope) */

#define WZ_BI ((volatile uint8_t *)0x0300)
#define BI_UNIT_B 11
#define BI_SWAP_START_B 100
#define BI_SWAP_SLOTS_B 104

#ifndef WOZ_SP_READFN
#define WOZ_SP_READFN 0
#endif
#ifndef WOZ_SP_WRITEFN
#define WOZ_SP_WRITEFN 0
#endif
#ifndef WOZ_SP_BUF
#define WOZ_SP_BUF 0
#endif
#ifndef WOZ_SP_BLK
#define WOZ_SP_BLK 0
#endif
#ifndef WOZ_BLOCKS
#define WOZ_BLOCKS 0
#endif

/* Swap blk callbacks add the swap-area base, then take the B1 path. */
int wz_swap_blk_rd(void *ctx, uint16_t blk512, uint8_t *buf512)
{
    return wz_blk_rd_b1(ctx, (uint16_t)(blk512 + wz_swap_base), buf512);
}

int wz_swap_blk_wr(void *ctx, uint16_t blk512, const uint8_t *buf512)
{
    return wz_blk_wr_b1(ctx, (uint16_t)(blk512 + wz_swap_base), buf512);
}

#ifdef WOZ_SP_KERNEL
/* SmartPort dispatch adapter over the kernel spblk driver
 * (sp_read_blk512/sp_write_blk512, addresses from the kernel link via
 * wozbind.inc). The kernel driver refuses non-Main buffers, so bounce
 * through $0800 — the same scratch the kernel's own RamWorks path
 * uses for its SmartPort buffer. Preconditions (spblk.inc): ALTZP /
 * RAMRD / RAMWRT off at entry, which the mount/store contexts satisfy;
 * sp_entry/sp_slot were set by the kernel hook before registration. */
__attribute__((used)) static volatile uint8_t wz_sp_unit_tmp;
__attribute__((used)) static volatile uint8_t wz_sp_rcflag;
__attribute__((used)) static volatile uint8_t wz_sp_rcerr;
__attribute__((used)) static struct { uint8_t op; uint16_t target; } wz_sp_stub = {0x4C, 0}; /* JMP target */

/* One shared 512 B bounce loop (A2-1159): two inlined memcpy(512)
 * expansions cost ~200 B of arena. Hand asm (~35 B): dst $02/$03,
 * src $04/$05, page counter $20 (scratch above the imaginary
 * registers, as in wz_copy_aux). */
static __attribute__((noinline)) void wz_copy512(uint8_t *dst, const uint8_t *src);
__asm__(
    ".section .text.wz_copy512,\"ax\",@progbits\n"
    ".globl wz_copy512\n"
    "wz_copy512:\n"
    "\tlda #2\n\tsta $20\n"
    "\tldy #0\n"
    "wz_copy512_page:\n"
    "\tlda ($04),y\n\tsta ($02),y\n\tiny\n\tbne wz_copy512_page\n"
    "\tinc $03\n\tinc $05\n\tdec $20\n\tbne wz_copy512_page\n"
    "\trts\n"
    ".text\n");

/* Aux-window copy for the kernel-driver adapter test fake (A2-1159):
 * $F0/$F1 = aux window ptr, $F2/$F3 = main buf ptr, $F4 = direction
 * (0 = read aux->buf, 1 = write buf->aux). Resides in the LC arena
 * so instruction fetch stays valid with RAMRD/RAMWRT on (LC reads
 * are not aux-redirected); entered by tail-jmp from the fake driver
 * at the kernel spblk entry, so RTS returns to the adapter. */
__asm__(
    ".section .text.wz_aux_copy512,\"ax\",@progbits\n"
    ".globl wz_aux_copy512\n"
    "wz_aux_copy512:\n"
    "\tlda #2\n\tsta $28\n"
    "\tlda $24\n\tbne wz_aux_copy_wr\n"
    "\tstz $C003\n"
    "\tldy #0\n"
    "wz_aux_copy_rd:\n"
    "\tlda ($20),y\n\tsta ($22),y\n\tiny\n\tbne wz_aux_copy_rd\n"
    "\tinc $21\n\tinc $23\n\tdec $28\n\tbne wz_aux_copy_rd\n"
    "\tstz $C002\n"
    "\tbra wz_aux_copy_done\n"
    "wz_aux_copy_wr:\n"
    "\tstz $C005\n"
    "\tldy #0\n"
    "wz_aux_copy_wrl:\n"
    "\tlda ($22),y\n\tsta ($20),y\n\tiny\n\tbne wz_aux_copy_wrl\n"
    "\tinc $21\n\tinc $23\n\tdec $28\n\tbne wz_aux_copy_wrl\n"
    "\tstz $C004\n"
    "wz_aux_copy_done:\n"
    "\tclc\n\tlda #0\n\trts\n"
    ".text\n");

/* Hand asm (A2-1159): the C body was 327 B of imaginary-register
 * shuffling. ABI: ctx $02/$03, param $04/$05; int result in A/X.
 * Temps: buf $10/$11, blk $12/$13, cmd $0E. $14 saved on the stack
 * across the driver call (callers may hold an arg count there).
 * Kernel cell addresses arrive as const vars (top-level asm takes
 * no operands); the indirect stores go through $20/$21. */
__attribute__((used)) static const uint16_t wz_addr_spbuf = WOZ_SP_BUF;
__attribute__((used)) static const uint16_t wz_addr_spblk = WOZ_SP_BLK;
__attribute__((used)) static const uint16_t wz_addr_readfn = WOZ_SP_READFN;
__attribute__((used)) static const uint16_t wz_addr_writefn = WOZ_SP_WRITEFN;
static int wz_sp_kernel(void *ctx, uint8_t *param);
__asm__(
    ".section .text.wz_sp_kernel,\"ax\",@progbits\n"
    ".globl wz_sp_kernel\n"
    "wz_sp_kernel:\n"
    "\tldy #2\n\tlda ($04),y\n\tsta $10\n\tiny\n\tlda ($04),y\n\tsta $11\n"
    "\tiny\n\tlda ($04),y\n\tsta $12\n\tiny\n\tlda ($04),y\n\tsta $13\n"
    "\tldy #0\n\tlda ($04),y\n\tsta $0E\n"
    "\tldy #5\n\tlda ($02),y\n\tsta wz_sp_unit_tmp\n"
    "\tlda $14\n\tpha\n"
    "\tlda $0E\n\tcmp #2\n\tbne wz_spk_cells\n"
    "\tlda #0\n\tsta $02\n\tlda #8\n\tsta $03\n"
    "\tlda $10\n\tsta $04\n\tlda $11\n\tsta $05\n"
    "\tjsr wz_copy512\n"
    "wz_spk_cells:\n"
    "\tlda wz_addr_spbuf\n\tsta $20\n\tlda wz_addr_spbuf+1\n\tsta $21\n"
    "\tldy #0\n\tlda #0\n\tsta ($20),y\n\tiny\n\tlda #8\n\tsta ($20),y\n"
    "\tlda wz_addr_spblk\n\tsta $20\n\tlda wz_addr_spblk+1\n\tsta $21\n"
    "\tldy #0\n\tlda $12\n\tsta ($20),y\n\tiny\n\tlda $13\n\tsta ($20),y\n"
    "\tiny\n\tlda #0\n\tsta ($20),y\n"
    "\tlda $0E\n\tcmp #1\n\tbeq wz_spk_rd\n"
    "\tlda wz_addr_writefn\n\tsta wz_sp_stub+1\n\tlda wz_addr_writefn+1\n\tsta wz_sp_stub+2\n"
    "\tbra wz_spk_call\n"
    "wz_spk_rd:\n"
    "\tlda wz_addr_readfn\n\tsta wz_sp_stub+1\n\tlda wz_addr_readfn+1\n\tsta wz_sp_stub+2\n"
    "wz_spk_call:\n"
    "\tlda wz_sp_unit_tmp\n\tldx #0\n\tjsr wz_sp_stub\n"
    "\tsta wz_sp_rcerr\n\tphp\n\tpla\n\tsta wz_sp_rcflag\n"
    "\tpla\n\tsta $14\n"
    "\tlda wz_sp_rcflag\n\tand #1\n\tbne wz_spk_fail\n"
    "\tlda $0E\n\tcmp #1\n\tbne wz_spk_ok\n"
    "\tlda $10\n\tsta $02\n\tlda $11\n\tsta $03\n"
    "\tlda #0\n\tsta $04\n\tlda #8\n\tsta $05\n"
    "\tjsr wz_copy512\n"
    "wz_spk_ok:\n"
    "\tlda #0\n\ttax\n\trts\n"
    "wz_spk_fail:\n"
    "\tlda #$FF\n\ttax\n\trts\n"
    ".text\n");
#endif

/* Production mount (wz_mount, the $BFEC vector target) is hand asm in
 * wozix_mli.c (A2-1201): it reads BI_UNIT/BI_FS_START straight from the
 * boot-info block and parses the superblock. */
int wz_mount(void);

void wz_boot_init_sw(void)
{
    wz_dev.unit = WZ_BI[BI_UNIT_B];
    wz_dev.bank = 0;
    wz_dev.sp_ctx = &wz_dev;
#ifdef WOZ_SP_KERNEL
    wz_dev.sp_dispatch = wz_sp_kernel;
#else
    wz_dev.sp_dispatch = 0;
#endif
    wz_swap_base = (uint16_t)WZ_BI[BI_SWAP_START_B] |
                   ((uint16_t)WZ_BI[BI_SWAP_START_B + 1] << 8);
    wz_sw.blk_rd = wz_swap_blk_rd;
    wz_sw.blk_wr = wz_swap_blk_wr;
    wz_sw.mem_rd = wz_aux_rd_b1;
    wz_sw.mem_wr = wz_aux_wr_b1;
    wz_sw.ctx = &wz_dev;
    /* Main-RAM bounce as the swap buffer (A2-1159): the adapter
     * already bounces every block through $0800, and a Main-RAM buf
     * is visible identically under every LC/Aux view the store/load
     * paths cycle through (the cache-slot alias was view-sensitive). */
    wz_sw.buf = (uint8_t *)(uintptr_t)0x0800;
    wz_sw.dev_blocks = (uint16_t)WZ_BI[BI_SWAP_SLOTS_B] * 94u;
}
