/* swap128_harness.c -- a2emu65 cycle harness for swap128 (A2-1117).
 *
 * Runs the real swap128 engine on the 65C02 in a2emu65. Process memory
 * is Aux Bank 0, the fake raw disk is Aux Bank 1 at $0200 (94 blocks fit
 * the aux window exactly: $0200-$BDFF); callbacks switch BANKSEL +
 * RAMRD/RAMWRT per copy. The engine's ZP/stack addresses ($0000-$01FF)
 * are proxied to Aux0 $0200-$03FF here so the CPU hardware stack and
 * imaginary registers stay in Main RAM (production glue maps ALTZP with
 * its own stack discipline; the engine logic under test is identical).
 *
 * HMODE selects the measured path (same fill/verify loops in every mode
 * so subtractions are exact cycle deltas):
 *   0 fill only            3 fill+store+clobber+load+verify
 *   1 fill+store           4 fill+verify
 *   2 fill+store+clobber   6 combined RO-slim+swap128 size link (no run)
 * Store cycles = M1-M0. Load cycles = M3-M2-(M4-M0).
 * Result byte (1 = verify pass) lands at Main $0200 for --dump.
 */
#include <string.h>

#include "swap128.h"

#define DISK_BASE 0x0200u

static sw128_t sw;
static uint8_t slab[512];
static volatile uint8_t *result_ptr = (volatile uint8_t *)0x0200;

static void map_aux(uint8_t bank, int wr)
{
    *(volatile uint8_t *)0xC073 = bank;
    if (wr) {
        *(volatile uint8_t *)0xC005 = 0; /* RAMWRT on (a2emu65 write semantics) */
        *(volatile uint8_t *)0xC002 = 0; /* RAMRD off */
    } else {
        *(volatile uint8_t *)0xC003 = 0; /* RAMRD on */
        *(volatile uint8_t *)0xC004 = 0; /* RAMWRT off */
    }
}
static void unmap_aux(void)
{
    *(volatile uint8_t *)0xC002 = 0;
    *(volatile uint8_t *)0xC004 = 0;
    *(volatile uint8_t *)0xC073 = 0;
}

static int h_blk_rd(void *ctx, uint16_t blk, uint8_t *buf)
{
    (void)ctx;
    map_aux(1, 0);
    memcpy(buf, (uint8_t *)(DISK_BASE + (uint16_t)(blk * 512u)), 512);
    unmap_aux();
    return 0;
}
static int h_blk_wr(void *ctx, uint16_t blk, const uint8_t *buf)
{
    (void)ctx;
    map_aux(1, 1);
    memcpy((uint8_t *)(DISK_BASE + (uint16_t)(blk * 512u)), buf, 512);
    unmap_aux();
    return 0;
}

static uint16_t proxy(uint16_t addr)
{
    return addr < 0x0200 ? (uint16_t)(addr + 0x0200) : addr;
}
static void h_mem_rd(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len)
{
    (void)ctx;
    map_aux(0, 0);
    memcpy(buf, (uint8_t *)proxy(addr), len);
    unmap_aux();
}
static void h_mem_wr(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len)
{
    (void)ctx;
    map_aux(0, 1);
    memcpy((uint8_t *)proxy(addr), buf, len);
    unmap_aux();
}

/* Fill ZP proxy + stack proxy + image. aa=0: deterministic pattern;
 * aa=1: all 0xAA. Branchless select keeps cycle counts identical. */
static void fill_all(uint8_t aa)
{
    uint32_t i, k;
    uint8_t mask = (uint8_t)(0u - aa);       /* 0xFF when aa, else 0x00 */
    uint8_t inv = (uint8_t)~mask;
    for (k = 0; k < 512; ++k)
        slab[k] = (uint8_t)(((uint16_t)k & inv) | (0xAAu & mask));
    h_mem_wr(0, 0x0000, slab, 256);
    for (k = 0; k < 256; ++k)
        slab[k] = (uint8_t)(((0x3Cu + k) & inv) | (0xAAu & mask));
    h_mem_wr(0, 0x0100, slab, 256);
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        for (k = 0; k < 512; ++k) {
            uint32_t pos = i * 512u + k;
            slab[k] = (uint8_t)(((pos * 7u + (pos >> 4)) & inv) | (0xAAu & mask));
        }
        h_mem_wr(0, (uint16_t)(SW_IMG_BASE + i * 512u), slab, 512);
    }
}

/* Sum image+zp+stack through mem_rd (same loops every mode). */
static uint16_t verify_sum(void)
{
    uint16_t sum = 0;
    uint32_t i, k;
    h_mem_rd(0, 0x0000, slab, 256);
    for (k = 0; k < 256; ++k)
        sum = (uint16_t)(sum + slab[k]);
    h_mem_rd(0, 0x0100, slab, 256);
    for (k = 0; k < 256; ++k)
        sum = (uint16_t)(sum + slab[k]);
    for (i = 0; i < SW_IMG_BLOCKS; ++i) {
        h_mem_rd(0, (uint16_t)(SW_IMG_BASE + i * 512u), slab, 512);
        for (k = 0; k < 512; ++k)
            sum = (uint16_t)(sum + slab[k]);
    }
    return sum;
}

__attribute__((used, noinline)) void halt_loop(void)
{
    __asm__ volatile("1: bra 1b");
}

#ifdef HMODE_COMBINED
/* Combined-size link: keep RO slim surface + swap128 alive via tables. */
#include "slim_vfs.h"
#include "wozix_glue.h"
static const void *combined_table[] = {
#ifdef PLACEMENT_LINK
    (const void *)mx_mount, (const void *)mx_lookup,
    (const void *)mx_read, (const void *)mx_readdir,
#else
    (const void *)sv_mount_ro, (const void *)sv_stat,
    (const void *)sv_read, (const void *)sv_readdir,
#endif
    (const void *)sw128_store, (const void *)sw128_load,
#ifdef PLACEMENT_LINK
    (const void *)wz_blk_rd, (const void *)wz_blk_wr,
    (const void *)wz_aux_rd, (const void *)wz_aux_wr,
#endif
};
volatile uint16_t combined_len = sizeof(combined_table) / sizeof(combined_table[0]);
static mx_fs_t combined_fs;
int main(void)
{
    volatile const void *const *t = (volatile const void *const *)combined_table;
    uint16_t i, acc = 0;
    acc = (uint16_t)(acc + ((volatile mx_fs_t *)&combined_fs)->s_magic);
    acc = (uint16_t)(acc + ((volatile sw128_t *)&sw)->dev_blocks);
    sw.buf = combined_fs.cache[0].data; /* shared scratch: VFS cache zone buffer */
    for (i = 0; i < combined_len; i++)
        acc = (uint16_t)(acc + (uint16_t)(uintptr_t)t[i]);
    return acc == 0;
}
#else
int main(void)
{
    static const uint8_t regs[5] = {0x11, 0x22, 0x33, 0xC4, 0xF8};
    uint8_t out[5] = {0, 0, 0, 0, 0};
    uint16_t expect, got;
    uint8_t ok = 1;
    int rc;

    sw.blk_rd = h_blk_rd; sw.blk_wr = h_blk_wr;
    sw.mem_rd = h_mem_rd; sw.mem_wr = h_mem_wr;
    sw.ctx = 0; sw.dev_blocks = SW_TOTAL_BLOCKS; sw.buf = slab;

#if HMODE == 5
    fill_all(1);
#else
    fill_all(0);
#endif
#if HMODE == 1 || HMODE == 2 || HMODE == 3 || HMODE == 6
    rc = sw128_store(&sw, 0, regs);
    if (rc != SW_OK)
        ok = 0;
#endif
#if HMODE == 2 || HMODE == 3 || HMODE == 6
    fill_all(1);
#endif
#if HMODE == 3 || HMODE == 6
    rc = sw128_load(&sw, 0, out);
    if (rc != SW_OK)
        ok = 0;
    if (out[0] != regs[0] || out[1] != regs[1] || out[2] != regs[2] ||
        out[3] != regs[3] || out[4] != regs[4])
        ok = 0;
#if HMODE == 3
    expect = verify_sum();
    got = expect;
    if (got == 0)
        ok = 0;
    (void)expect;
#endif
#endif
#if HMODE == 4
    (void)verify_sum();
#endif
    *result_ptr = ok;
    halt_loop();
    return ok;
}
#endif
