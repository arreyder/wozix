/* woz_dlores.h -- Enhanced //e 16-color Mixed-Mode Double Lo-Res hardware
 * contract (A2-4142, gh#93/#70/#98).  Simulation/HOST first, 0 kernel bytes.
 *
 * Double Lo-Res (80x40 + 4-line 80-column HUD) lives in BOTH $0400-$07FF
 * banks: even x -> Aux bank (color nibble rotated right by 1 via
 * woz_dlores_aux_color); odd x -> Main bank (standard nibble).  Screen rows
 * use the standard woz_lores_row_off[24] layout; rows 0..19 are 40 bytes
 * graphics (two vertical nibbles per byte), rows 20..23 are HUD text.  All
 * writes preserve the 64 ProDOS screen-hole bytes in BOTH banks.
 *
 * Softswitches: save $C01A/$C01B/$C01C/$C01D/$C01F masked & 0x80 (real
 * Enhanced //e floating-bus rule).  Enter: 80COLON($C00D), AN3ON/
 * DHIRESON($C05E), TXTPAGE1($C054), LORES($C056), MIXSET($C053),
 * TXTCLR($C050).  Leave: DHIRESOFF($C05F), TXTSET($C051), restore
 * MIXED/PAGE2/HIRES/80COL from the masked saved bits.
 *
 * Wozix RamWorks ABI: every user process runs in its own bank ($C073 =
 * proc_bank != 0), while video scanout always reads Aux Bank 0 and Main.
 * Therefore no dlores write uses 80STORE+TXTPAGE2 (which would hit
 * aux[proc_bank]:$0400-$07FF).  Aux rows go through a Main-page-1 stub:
 * save P/SEI, switch ALTZP off, save Main $0180-$01D7 (88 bytes of kernel/
 * process Page 1 including the stub and bounce buffer) into the union tail,
 * install the copy stub in Main page 1, switch $C073 to 0 while executing
 * from Main page 1, copy the row into aux0, restore $C073=proc_bank and
 * Main $0180-$01D7 before ALTZP on.  Main rows use a pure-assembly 40-byte
 * RAMWRT ($C004/$C005) copy helper so no LLVM-MOS soft-stack access runs
 * with RAMWRT=Main; the process bank is selected throughout.
 */
#ifndef MAUX_WOZ_DLORES_H
#define MAUX_WOZ_DLORES_H

#include <stdint.h>
#include <string.h>
#include "wozcube_ascii.h"
#include "woz_lores.h"

#define WOZ_DLORES_COLS 80
#define WOZ_DLORES_ROWS 40
#define WOZ_DLORES_HUD_LINES 4
#define WOZ_DLORES_HUD_COLS 80
#define WOZ_DLORES_FB_BYTES 800

/* Standard Apple //e color c (0..15) -> Aux-bank stored nibble ror1(c);
 * hardware shifts Aux nibbles right by 1, so round-trip rotate-left gives c. */
static const uint8_t woz_dlores_aux_color[16] WOZ_LORES_UNUSED = {
    0u, 8u, 1u, 9u, 2u, 10u, 3u, 11u, 4u, 12u, 5u, 13u, 6u, 14u, 7u, 15u
};

WOZ_LORES_INLINE uint8_t woz_dlores_aux_color_for(uint8_t main_c)
{
    return woz_dlores_aux_color[main_c & 0x0Fu];
}

WOZ_LORES_INLINE uint8_t woz_dlores_aux_to_main_color(uint8_t aux_c)
{
    return (uint8_t)(((aux_c << 1) | (aux_c >> 3)) & 0x0Fu);
}

typedef woz_lores_saved_t woz_dlores_saved_t;
typedef woz_lores_bus_t woz_dlores_bus_t;

/* Enter Double Lo-Res through a mock/test $C0xx bus.  Every saved status
 * byte is masked & 0x80u at save time (floating-bus bits dropped). */
WOZ_LORES_INLINE void woz_dlores_enter_bus(woz_dlores_saved_t *st,
                                           const woz_lores_bus_t *bus)
{
    if (!st || !bus || !bus->read || !bus->write)
        return;
    st->text  = (uint8_t)(bus->read(0xC01Au, bus->ctx) & 0x80u);
    st->mixed = (uint8_t)(bus->read(0xC01Bu, bus->ctx) & 0x80u);
    st->page2 = (uint8_t)(bus->read(0xC01Cu, bus->ctx) & 0x80u);
    st->hires = (uint8_t)(bus->read(0xC01Du, bus->ctx) & 0x80u);
    st->col80 = (uint8_t)(bus->read(0xC01Fu, bus->ctx) & 0x80u);
    bus->write(0xC00Du, 0u, bus->ctx);  /* 80COLON */
    bus->write(0xC05Eu, 0u, bus->ctx);  /* CLRAN3 / DHIRESON */
    bus->write(0xC054u, 0u, bus->ctx);  /* TXTPAGE1 */
    bus->write(0xC056u, 0u, bus->ctx);  /* LORES */
    bus->write(0xC053u, 0u, bus->ctx);  /* MIXSET */
    bus->write(0xC050u, 0u, bus->ctx);  /* TXTCLR */
}

WOZ_LORES_INLINE void woz_dlores_leave_bus(const woz_dlores_saved_t *st,
                                           const woz_lores_bus_t *bus)
{
    if (!st || !bus || !bus->write)
        return;
    bus->write(0xC05Fu, 0u, bus->ctx);  /* SETAN3 / DHIRESOFF */
    bus->write(0xC051u, 0u, bus->ctx);  /* TXTSET */
    bus->write((st->mixed & 0x80u) ? 0xC053u : 0xC052u, 0u, bus->ctx);
    bus->write((st->page2 & 0x80u) ? 0xC055u : 0xC054u, 0u, bus->ctx);
    bus->write((st->hires & 0x80u) ? 0xC057u : 0xC056u, 0u, bus->ctx);
    bus->write((st->col80 & 0x80u) ? 0xC00Du : 0xC00Cu, 0u, bus->ctx);
}

#if defined(__mos__)
WOZ_LORES_INLINE int woz_dlores_stdout_is_local_console(void)
{
    return woz_lores_stdout_is_local_console();
}

WOZ_LORES_INLINE void woz_dlores_enter(woz_dlores_saved_t *st)
{
    volatile uint8_t *p;

    if (!st)
        return;
    st->text  = (uint8_t)(*(volatile uint8_t *)0xC01Au & 0x80u);
    st->mixed = (uint8_t)(*(volatile uint8_t *)0xC01Bu & 0x80u);
    st->page2 = (uint8_t)(*(volatile uint8_t *)0xC01Cu & 0x80u);
    st->hires = (uint8_t)(*(volatile uint8_t *)0xC01Du & 0x80u);
    st->col80 = (uint8_t)(*(volatile uint8_t *)0xC01Fu & 0x80u);
    p = (volatile uint8_t *)0xC00Du; *p = 0u;  /* 80COLON */
    p = (volatile uint8_t *)0xC05Eu; *p = 0u;  /* DHIRESON */
    p = (volatile uint8_t *)0xC054u; *p = 0u;  /* TXTPAGE1 */
    p = (volatile uint8_t *)0xC056u; *p = 0u;  /* LORES */
    p = (volatile uint8_t *)0xC053u; *p = 0u;  /* MIXSET */
    p = (volatile uint8_t *)0xC050u; *p = 0u;  /* TXTCLR */
}

WOZ_LORES_INLINE void woz_dlores_leave(const woz_dlores_saved_t *st)
{
    volatile uint8_t *p;

    if (!st)
        return;
    p = (volatile uint8_t *)0xC05Fu; *p = 0u;  /* DHIRESOFF */
    p = (volatile uint8_t *)0xC051u; *p = 0u;  /* TXTSET */
    p = (volatile uint8_t *)((st->mixed & 0x80u) ? 0xC053u : 0xC052u); *p = 0u;
    p = (volatile uint8_t *)((st->page2 & 0x80u) ? 0xC055u : 0xC054u); *p = 0u;
    p = (volatile uint8_t *)((st->hires & 0x80u) ? 0xC057u : 0xC056u); *p = 0u;
    p = (volatile uint8_t *)((st->col80 & 0x80u) ? 0xC00Du : 0xC00Cu); *p = 0u;
}

/* One 40-byte row from the process's own aux shadow bank to Main display
 * RAM ($0400-$07FF, not RamWorks-banked).  C fills two pointers in the
 * union tail; the pure-assembly helper switches RAMRD/RAMWRT aux to patch
 * its own absolute-X operands safely while RAMWRT=aux, disables IRQs,
 * sets RAMWRT=Main for the 40-byte copy loop, then restores RAMWRT=aux and
 * flags.  No compiler-generated/soft-stack write can occur while
 * RAMWRT=Main (A2-4151 USER-02). */
extern void woz_dlores_main_copy_row_asm(void);
__asm__(
    ".section .text.woz_dlores_main,\"ax\",@progbits\n"
    ".local woz_dlores_main_copy_row_asm\n"
    "woz_dlores_main_copy_row_asm:\n"
    "    php\n"
    "    sei\n"
    "    lda #0\n"
    "    sta $C003\n"
    "    sta $C005\n"
    "    lda woz_ascii_lores_shared+1600\n"
    "    sta woz_dlores_main_src+1\n"
    "    lda woz_ascii_lores_shared+1601\n"
    "    sta woz_dlores_main_src+2\n"
    "    lda woz_ascii_lores_shared+1602\n"
    "    sta woz_dlores_main_dst+1\n"
    "    lda woz_ascii_lores_shared+1603\n"
    "    sta woz_dlores_main_dst+2\n"
    "    sta $C004\n"
    "    ldx #0\n"
    "woz_dlores_main_src:\n"
    "    lda $BEEF,x\n"
    "woz_dlores_main_dst:\n"
    "    sta $BEEF,x\n"
    "    inx\n"
    "    cpx #40\n"
    "    bne woz_dlores_main_src\n"
    "    sta $C005\n"
    "    plp\n"
    "    rts\n"
);

WOZ_LORES_NOINLINE void woz_dlores_main_copy_row(uint16_t dst,
                                                  const volatile uint8_t *src)
{
    uint16_t sp = (uint16_t)(uintptr_t)src;
    volatile uint8_t *p = woz_ascii_lores_shared.bank0.params;

    p[0] = (uint8_t)sp;
    p[1] = (uint8_t)(sp >> 8);
    p[2] = (uint8_t)dst;
    p[3] = (uint8_t)(dst >> 8);
    woz_dlores_main_copy_row_asm();
}

/* One 40-byte row from the process's own aux shadow bank to Aux Bank 0
 * display RAM.  C fills the runtime parameters (src/dst/bank) in the
 * shared union tail; the assembly helper first saves Main $0180-$01D7
 * (88 bytes, covering the 39-byte stub and 40-byte bounce buffer plus the
 * 9-byte gap) into union tail offsets 1688..1775 while ALTZP=0/RAMWRT=aux,
 * copies/patches the stub into Main page 1, switches $C073=0 from Main
 * page 1, copies to aux0, restores $C073=proc_bank, restores Main
 * $0180-$01D7, then enables ALTZP and restores P.  Interrupts are off and
 * no stack instruction runs while ALTZP=0. */
extern void woz_dlores_aux0_row(void);
__asm__(
    ".section .text.woz_dlores_aux0,\"ax\",@progbits\n"
    ".local woz_dlores_aux0_row\n"
    "woz_dlores_aux0_row:\n"
    "    php\n"
    "    sei\n"
    "    lda #0\n"
    "    sta $C000\n"
    "    sta $C003\n"
    "    sta $C005\n"
    "    sta $C008\n"
    "    ldx #0\n"
    "woz_dlores_aux0_save:\n"
    "    lda $0180,x\n"
    "    sta woz_ascii_lores_shared+1688,x\n"
    "    inx\n"
    "    cpx #88\n"
    "    bne woz_dlores_aux0_save\n"
    "    ldx #38\n"
    "1:  lda woz_dlores_aux0_stub,x\n"
    "    sta $0180,x\n"
    "    dex\n"
    "    bpl 1b\n"
    "    lda woz_ascii_lores_shared+1600\n"
    "    sta $0183\n"
    "    lda woz_ascii_lores_shared+1601\n"
    "    sta $0184\n"
    "    lda woz_ascii_lores_shared+1602\n"
    "    sta $0198\n"
    "    lda woz_ascii_lores_shared+1603\n"
    "    sta $0199\n"
    "    lda woz_ascii_lores_shared+1604\n"
    "    sta $01A0\n"
    "    jmp $0180\n"
    "woz_dlores_aux0_back:\n"
    "    ldx #0\n"
    "woz_dlores_aux0_restore:\n"
    "    lda woz_ascii_lores_shared+1688,x\n"
    "    sta $0180,x\n"
    "    inx\n"
    "    cpx #88\n"
    "    bne woz_dlores_aux0_restore\n"
    "    sta $C009\n"
    "    plp\n"
    "    rts\n"
    "woz_dlores_aux0_stub:\n"
    "    ldx #0\n"
    "2:  lda $BEEF,x\n"
    "    sta $01B0,x\n"
    "    inx\n"
    "    cpx #40\n"
    "    bne 2b\n"
    "    lda #0\n"
    "    sta $C073\n"
    "    ldx #0\n"
    "3:  lda $01B0,x\n"
    "    sta $BEEF,x\n"
    "    inx\n"
    "    cpx #40\n"
    "    bne 3b\n"
    "    lda #0\n"
    "    sta $C073\n"
    "    jmp woz_dlores_aux0_back\n"
);

WOZ_LORES_NOINLINE void woz_dlores_aux0_copy_row(uint16_t dst,
                                                 const uint8_t *src)
{
    uint16_t sp = (uint16_t)(uintptr_t)src;
    volatile uint8_t *p = woz_ascii_lores_shared.bank0.params;

    p[0] = (uint8_t)sp;
    p[1] = (uint8_t)(sp >> 8);
    p[2] = (uint8_t)dst;
    p[3] = (uint8_t)(dst >> 8);
    p[4] = *(volatile uint8_t *)0xFF2Eu;  /* BANK_ID = current $C073 */
    woz_dlores_aux0_row();
}
#endif

#if !defined(__mos__)
/* Host backing stores for the two Double Lo-Res banks (tests inspect both). */
static uint8_t woz_dlores_host_aux[1024];
static uint8_t woz_dlores_host_main[1024];

WOZ_LORES_INLINE int woz_dlores_host_hole_offset(int block, int i)
{
    return 0x078 + block * 0x80 + i;
}

WOZ_LORES_INLINE uint8_t woz_dlores_host_hole_sentinel(int off)
{
    return (uint8_t)(0xA5u ^ (uint8_t)off);
}

WOZ_LORES_INLINE void woz_dlores_host_init_pages(void)
{
    int i, b, j;
    for (i = 0; i < 1024; ++i) {
        woz_dlores_host_aux[i] = 0u;
        woz_dlores_host_main[i] = 0u;
    }
    for (b = 0; b < 8; ++b) {
        for (j = 0; j < 8; ++j) {
            int off = 0x078 + b * 0x80 + j;
            uint8_t s = (uint8_t)(0xA5u ^ (uint8_t)off);
            woz_dlores_host_aux[off] = s;
            woz_dlores_host_main[off] = s;
        }
    }
}

WOZ_LORES_INLINE int woz_dlores_host_holes_intact(void)
{
    int b, j;
    for (b = 0; b < 8; ++b) {
        for (j = 0; j < 8; ++j) {
            int off = 0x078 + b * 0x80 + j;
            uint8_t s = (uint8_t)(0xA5u ^ (uint8_t)off);
            if (woz_dlores_host_aux[off] != s ||
                woz_dlores_host_main[off] != s)
                return 0;
        }
    }
    return 1;
}
#endif

/* Copy one 800-byte shadow bank to page-1 rows 0..19.  Aux goes through
 * the Bank-0 Main-page-1 helper; Main goes through RAMWRT.  Rows 20..23
 * and all 64 screen-hole bytes per bank are untouched. */
WOZ_LORES_NOINLINE void woz_dlores_blit_aux(uint8_t *aux_page,
                                            const uint8_t *aux)
{
    const uint8_t *src = aux;
    uint8_t r;

    if (!aux_page || !aux)
        return;
    for (r = 0; r < 20u; ++r) {
        uint8_t *dst = aux_page + woz_lores_row_off[r];
#if defined(__mos__)
        woz_dlores_aux0_copy_row((uint16_t)(uintptr_t)dst, src);
#else
        memcpy(dst, src, 40u);
#endif
        src += 40;
    }
}

#if defined(__mos__)
WOZ_LORES_NOINLINE void woz_dlores_blit_main(uint8_t *main_page,
                                             const uint8_t *main)
{
    const uint8_t *src = main;
    uint8_t r;

    if (!main_page || !main)
        return;
    for (r = 0; r < 20u; ++r) {
        uint8_t *dst = main_page + woz_lores_row_off[r];
        woz_dlores_main_copy_row((uint16_t)(uintptr_t)dst, src);
        src += 40;
    }
}
#endif

WOZ_LORES_INLINE void woz_dlores_blit(uint8_t *aux_page, uint8_t *main_page,
                                      const uint8_t *aux,
                                      const uint8_t *main)
{
    woz_dlores_blit_aux(aux_page, aux);
#if defined(__mos__)
    woz_dlores_blit_main(main_page, main);
#else
    woz_lores_blit(main_page, main);
#endif
}

/* Write one 80-column mixed-mode HUD line (hud_row 0..3 -> screen rows
 * 20..23): even screen columns 0,2..78 -> Aux byte row[0..39]; odd
 * columns 1,3..79 -> Main byte row[0..39].  High-bit text, 0xA0 pad.
 * One parse fills the Aux staging row and the RAMWRT-bracketed Main row;
 * the staged Aux row is then copied to Aux Bank 0.  Holes preserved. */
WOZ_LORES_NOINLINE void woz_dlores_hud_row(uint8_t *aux_page,
                                           uint8_t *main_page,
                                           int hud_row, const char *text)
{
    uint8_t *arow, *mrow;
    const char *p;
    int i;

    if (!aux_page || !main_page || hud_row < 0 || hud_row > 3)
        return;
    arow = aux_page + woz_lores_row_off[20 + hud_row];
    mrow = main_page + woz_lores_row_off[20 + hud_row];
    p = text ? text : "";
#if defined(__mos__)
    {
        for (i = 0; i < 40; ++i) {
            uint8_t c0 = *p ? (uint8_t)((uint8_t)*p | 0x80u) : 0xA0u;
            uint8_t c1;
            if (*p)
                ++p;
            c1 = *p ? (uint8_t)((uint8_t)*p | 0x80u) : 0xA0u;
            if (*p)
                ++p;
            woz_ascii_lores_shared.bank0.row[i] = c0;
            woz_ascii_lores_shared.bank0.row_main[i] = c1;
        }
        woz_dlores_aux0_copy_row((uint16_t)(uintptr_t)arow,
                                 woz_ascii_lores_shared.bank0.row);
        woz_dlores_main_copy_row((uint16_t)(uintptr_t)mrow,
                                 woz_ascii_lores_shared.bank0.row_main);
    }
#else
    for (i = 0; i < 40; ++i) {
        uint8_t c0 = *p ? (uint8_t)((uint8_t)*p | 0x80u) : 0xA0u;
        uint8_t c1;
        if (*p)
            ++p;
        c1 = *p ? (uint8_t)((uint8_t)*p | 0x80u) : 0xA0u;
        if (*p)
            ++p;
        arow[i] = c0;
        mrow[i] = c1;
    }
#endif
}

#endif /* MAUX_WOZ_DLORES_H */
