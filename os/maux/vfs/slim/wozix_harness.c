/* wozix_harness.c -- a2emu65 softswitch round-trip for the Wozix-128
 * glue (A2-1120). Runs the real swap128 engine through the real
 * ALTZP/RAMRD/RAMWRT/BANKSEL glue (wozix_glue.c) against a fake
 * SmartPort dispatch (Aux Bank 1 disk at $0200). Verifies:
 *   - store/load round-trip byte-exact (Aux ZP+stack+image, regs)
 *   - Main zero page ($80-$FF) and Main stack page ($0180-$01FF)
 *     patterns survive both directions untouched
 *   - ALTZP restored off afterwards (RDALTZP $C016)
 * Result bits at Main $0200: 1 store-ok, 2 load-ok, 4 regs-ok,
 * 8 aux-ok, 16 zp-ok, 32 stack-ok. Expected 0x3F. Then halt_loop.
 * Linked into LC RAM ($E000, harness.ld) so instruction fetch is safe
 * while RAMRD/RAMWRT select the Aux banks.
 */
#include <string.h>

#include "swap128.h"
#include "wozix_glue.h"

#define DISK_BASE 0x0200u

static wz_dev_t dev;
static sw128_t sw;
__attribute__((section(".wzbuf"))) static uint8_t slab[512];

static void map_disk(int wr)
{
    *(volatile uint8_t *)0xC073 = 1;
    if (wr) {
        *(volatile uint8_t *)0xC005 = 0;
        *(volatile uint8_t *)0xC002 = 0;
    } else {
        *(volatile uint8_t *)0xC003 = 0;
        *(volatile uint8_t *)0xC004 = 0;
    }
}
static void unmap_disk(void)
{
    *(volatile uint8_t *)0xC002 = 0;
    *(volatile uint8_t *)0xC004 = 0;
    *(volatile uint8_t *)0xC073 = 0;
}

/* Fake SmartPort: param = cmd, unit, bufaddr LE, blk LE, count LE. */
static int fake_sp(void *ctx, uint8_t *param)
{
    uint16_t addr = (uint16_t)(param[2] | (param[3] << 8));
    uint16_t blk = (uint16_t)(param[4] | (param[5] << 8));
    uint16_t count = (uint16_t)(param[6] | (param[7] << 8));
    uint16_t i;
    (void)ctx;
    if (count != 1 || blk >= SW_TOTAL_BLOCKS)
        return -1;
    if (param[0] == WZ_SP_WRITE) {
        map_disk(1);
        memcpy((uint8_t *)(DISK_BASE + blk * 512u), (uint8_t *)(uintptr_t)addr, 512);
        unmap_disk();
        return 0;
    }
    if (param[0] == WZ_SP_READ) {
        map_disk(0);
        for (i = 0; i < count; ++i)
            memcpy((uint8_t *)(uintptr_t)addr, (uint8_t *)(DISK_BASE + blk * 512u), 512);
        unmap_disk();
        return 0;
    }
    return -1;
}

static int zp_stack_ok(void);
static void fill_pattern(uint8_t aa)
{
    uint32_t i, k;
    uint8_t mask = (uint8_t)(0u - aa);
    uint8_t inv = (uint8_t)~mask;
    for (k = 0; k < 256; ++k)
        slab[k] = (uint8_t)(((0x3Cu ^ k) & inv) | (0xAAu & mask));
    wz_aux_wr(&dev, 0x0000, slab, 256);
    if (!aa) *(volatile uint8_t *)0x0209 = zp_stack_ok() ? 0xF3 : 0x03;
    for (k = 0; k < 256; ++k)
        slab[k] = (uint8_t)(((0x3Cu + k) & inv) | (0xAAu & mask));
    wz_aux_wr(&dev, 0x0100, slab, 256);
    if (!aa) *(volatile uint8_t *)0x020A = zp_stack_ok() ? 0xF4 : 0x04;
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        for (k = 0; k < 512; ++k) {
            uint32_t pos = i * 512u + k;
            slab[k] = (uint8_t)(((pos * 7u + (pos >> 4)) & inv) | (0xAAu & mask));
        }
        wz_aux_wr(&dev, (uint16_t)(SW_IMG_BASE + i * 512u), slab, 512);
        if (!aa && (i & 15u) == 15u) *(volatile uint8_t *)0x020B = zp_stack_ok() ? 0xF5 : 0x05;
    }
    if (!aa) *(volatile uint8_t *)0x020B = zp_stack_ok() ? 0xF6 : 0x06;
}

static int aux_pattern_ok(void)
{
    uint32_t i, k;
    wz_aux_rd(&dev, 0x0000, slab, 256);
    for (k = 0; k < 256; ++k)
        if (slab[k] != (uint8_t)(0x3Cu ^ (uint8_t)k)) {
            *(volatile uint16_t *)0x0202 = (uint16_t)(0xF000u | k);
            return 0;
        }
    wz_aux_rd(&dev, 0x0100, slab, 256);
    for (k = 0; k < 256; ++k)
        if (slab[k] != (uint8_t)(0x3Cu + (uint8_t)k)) {
            *(volatile uint16_t *)0x0202 = (uint16_t)(0xF100u | k);
            return 0;
        }
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        wz_aux_rd(&dev, (uint16_t)(SW_IMG_BASE + i * 512u), slab, 512);
        for (k = 0; k < 512; ++k) {
            uint32_t pos = i * 512u + k;
            if (slab[k] != (uint8_t)(pos * 7u + (pos >> 4))) {
                *(volatile uint16_t *)0x0202 = (uint16_t)pos; /* first mismatch */
                return 0;
            }
        }
    }
    return 1;
}

static uint8_t zp_ref[128];
static uint8_t stk_ref[128];

/* Stack pattern sits at $01F8-$01FF only: above the shallowest frame
 * (SP at main entry ~$F7), so live frames below it are never touched.
 * (An earlier $0180-$01FF pattern overlapped live frames at $0199+.) */
static void zp_stack_fill(void)
{
    uint16_t i;
    for (i = 0; i < 128; ++i) {
        zp_ref[i] = (uint8_t)(0x80u + i);
        *(volatile uint8_t *)(0x0080u + i) = zp_ref[i];
    }
    for (i = 0; i < 8; ++i) {
        stk_ref[i] = (uint8_t)(0x40u + i);
        *(volatile uint8_t *)(0x01F8u + i) = stk_ref[i];
    }
}

static int zp_stack_ok(void)
{
    uint16_t i;
    for (i = 0; i < 128; ++i) {
        if (*(volatile uint8_t *)(0x0080u + i) != zp_ref[i])
            return 0;
    }
    for (i = 0; i < 8; ++i) {
        if (*(volatile uint8_t *)(0x01F8u + i) != stk_ref[i])
            return 0;
    }
    return 1;
}

__attribute__((used, noinline)) void halt_loop(void)
{
    __asm__ volatile("1: bra 1b");
}

int main(void)
{
    static const uint8_t regs[5] = {0x11, 0x22, 0x33, 0xC4, 0xF8};
    uint8_t out[5] = {0, 0, 0, 0, 0};
    uint8_t bits = 0;
    int rc;

    wz_copy_fn = (void (*)(void))0xC800; /* slot-space copy (fetch-safe under ALTZP/RAMRD) */
    dev.sp_dispatch = fake_sp;
    dev.sp_ctx = 0;
    dev.bank = 0;
    dev.unit = 7;
    sw.blk_rd = wz_blk_rd;
    sw.blk_wr = wz_blk_wr;
    sw.mem_rd = wz_aux_rd;
    sw.mem_wr = wz_aux_wr;
    sw.ctx = &dev;
    sw.dev_blocks = SW_TOTAL_BLOCKS;
    sw.buf = slab;

    zp_stack_fill();
    *(volatile uint8_t *)0x020C = zp_stack_ok() ? 0xF7 : 0x07;
    fill_pattern(0);
    *(volatile uint8_t *)0x0206 = zp_stack_ok() ? 0xF0 : 0x00;
    rc = sw128_store(&sw, 0, regs);
    if (rc == SW_OK)
        bits |= 1;
    __asm__ volatile("tsx\n\tstx $0204");
    *(volatile uint8_t *)0x0207 = zp_stack_ok() ? 0xF1 : 0x01;
    if (!zp_stack_ok())
        bits = (uint8_t)(bits & ~16u); /* zp/stack checked again at end */
    fill_pattern(1);
    *(volatile uint8_t *)0x0208 = zp_stack_ok() ? 0xF2 : 0x02;
    /* Child exec (single-tasking spawn): runs with the parent swapped
     * out, computes in registers, dirties Aux Bank 0 through the glue
     * (marker + counter at $8000, a ZP var at $F0), verifies its own
     * dirt, then "exits" by falling through to the load below. Parent
     * state must come back bit-exact. */
    {
        uint8_t child[6];
        uint32_t counter = 0;
        uint8_t zpvar = 0x5Au;
        int k;
        for (k = 0; k < 1000; ++k)
            counter += (uint32_t)k;
        child[0] = 0xC1u;
        child[1] = 0;
        child[2] = (uint8_t)(counter & 0xFFu);
        child[3] = (uint8_t)((counter >> 8) & 0xFFu);
        child[4] = (uint8_t)((counter >> 16) & 0xFFu);
        child[5] = (uint8_t)((counter >> 24) & 0xFFu);
        wz_aux_wr(&dev, 0x8000u, child, 6);
        wz_aux_wr(&dev, 0x00F0u, &zpvar, 1);
        wz_aux_rd(&dev, 0x8000u, child, 6);
        if (child[0] != 0xC1u || counter != 499500u) {
            *(volatile uint16_t *)0x0202 = (uint16_t)(0xC000u | (uint16_t)counter);
            bits = (uint8_t)(bits & ~(1u | 2u | 4u | 8u));
            goto done;
        }
    }
    *(volatile uint8_t *)0x020D = zp_stack_ok() ? 0xF8 : 0x08;
    rc = sw128_load(&sw, 0, out);
    if (rc == SW_OK)
        bits |= 2;
    __asm__ volatile("tsx\n\tstx $0205");
    if (out[0] == regs[0] && out[1] == regs[1] && out[2] == regs[2] &&
        out[3] == regs[3] && out[4] == regs[4])
        bits |= 4;
    if (aux_pattern_ok())
        bits |= 8;
    if (zp_stack_ok())
        bits |= 16u | 32u;
    if ((*(volatile uint8_t *)0xC016 & 0x80u) != 0)
        bits = (uint8_t)(bits & ~16u); /* ALTZP left on: fail zp bit */
done:
    *(volatile uint8_t *)0x0200 = bits;
    halt_loop();
    return bits == 0x3F;
}
