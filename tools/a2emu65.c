/*
 * a2emu65 -- Fast cycle-accurate Enhanced Apple //e (W65C02) + RamWorks +
 * Language Card + Main/Aux softswitch host test runner powered by vrEmu6502.
 *
 * Models:
 *   - WDC 65C02 (CPU_W65C02) via vrEmu6502
 *   - 64 KiB Main RAM + 64x 64 KiB RamWorks Aux banks ($C073 BANKSEL)
 *   - Main/Aux $0200-$BFFF ($C002-$C005, status $C013/$C014)
 *   - Main/Aux ZP/Stack/LC ($C008/$C009, status $C016)
 *   - Language Card Bank 1 & Bank 2 ($C080-$C08F, status $C011/$C012)
 *   - Optional Apple //e video/memory softswitch model (--video-mmu):
 *     80STORE/PAGE2/HIRES/AN3/80COL/TEXT/MIX routing and readback
 *     ($C018/$C01A-$C01D/$C01F), RamWorks $C073 aux selection, and
 *     DISPLAY_PAGE2 = PAGE2 && !80STORE.  Off by default so older tests
 *     that preload status bytes as plain RAM keep their exact behavior.
 *   - Optional IRQ injection at a given cycle (--irq-at <cycles>, one-cycle
 *     pulse) or a latched IRQ held pending until first taken
 *     (--irq-latch-at <cycles>), plus --dump-switch-state for model state
 *   - Optional Mockingboard in slot 4 (--mockingboard): the 6522 VIA at
 *     $C400 whose T1L-L latch answers the kernel's own echo probe, with
 *     the AY-3-8910's data bus on VIA port A and its control bus on port
 *     B, plus a --mb-trace register log (A2-1074's boot chime)
 *   - Optional WPU fast data plane device model in slot 5 (--wpu-fast):
 *     $C0D0-$C0DF register mailbox + $C500-$C5FF burst FIFO with
 *     FastPlane ordering/limits/status/results, plus --wpu-fast-trace
 *     (A2-3585/A2-3592 host verification; default behavior unchanged)
 *
 * Usage:
 *   a2emu65 --load main:0x4000:prog.bin --pc 0x4000 [--trace] [--irq-at 50]
 *           [--irq-latch-at 50] [--max-cycles 100000] [--halt-pc 0xFFFF]
 *           [--dump main:0x0300:16] [--video-mmu] [--dump-switch-state]
 *           [--mockingboard] [--mb-trace <file>] [--wpu-fast]
 *           [--wpu-fast-relaxed-limits] [--wpu-fast-stall]
 *           [--wpu-fast-trace <file>]
 */
#define VR_EMU_6502_STATIC
#include "vendor/vrEmu6502/src/vrEmu6502.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define MAX_AUX_BANKS 64

static uint8_t main_ram[65536];
static uint8_t main_lc_b1[0x1000];  /* $D000-$DFFF bank 1 */
static uint8_t main_lc_b2[0x1000];  /* $D000-$DFFF bank 2 */
static uint8_t main_lc_hi[0x2000];  /* $E000-$FFFF */
static uint8_t rom_hi[0x3000];      /* $D000-$FFFF ROM fallback */
static bool main_page1_loaded[0x100]; /* bytes supplied by --load main:$0100-$01FF */

static uint8_t aux_ram[MAX_AUX_BANKS][65536];
static uint8_t aux_lc_b1[MAX_AUX_BANKS][0x1000];
static uint8_t aux_lc_b2[MAX_AUX_BANKS][0x1000];
static uint8_t aux_lc_hi[MAX_AUX_BANKS][0x2000];

/* Apple //e MMU softswitches */
static bool sw_ramrd = false;    /* $C002/$C003 -> $C013 */
static bool sw_ramwrt = false;   /* $C004/$C005 -> $C014 */
static bool sw_altzp = false;    /* $C008/$C009 -> $C016 */
static bool sw_lc_bank2 = true;  /* $C011: bit7=1 -> bank 2, 0 -> bank 1 */
static bool sw_lc_read = false;  /* $C012: bit7=1 -> LC RAM read, 0 -> ROM */
static bool sw_lc_write = false; /* LC RAM write enabled */
static bool sw_lc_prewrite = false;
static uint8_t sw_banksel = 0;   /* $C073 RamWorks bank (0..63) */

/* Apple //e video/MMU softswitches -- opt-in (--video-mmu) so existing
 * fixtures that rely on plain main_ram at $C0xx keep their behavior. */
static bool video_mmu = false;
static bool sw_80store = false;  /* $C000/$C001 -> RD $C018 */
static bool sw_page2 = false;    /* $C054/$C055 -> RD $C01C */
static bool sw_hires = false;    /* $C056/$C057 -> RD $C01D */
static bool sw_an3_high = true;  /* $C05E low (DHGR), $C05F high (plain); reset high */
static bool sw_80col = false;    /* $C00C off, $C00D on -> RD $C01F */
static bool sw_text = true;      /* $C050 graphics, $C051 text -> RD $C01A */
static bool sw_mix = false;      /* $C052 off, $C053 on -> RD $C01B */
static bool dump_switch_state = false;

/* 80STORE overrides RAMRD/RAMWRT for $0400-$07FF and, when HIRES is on,
 * $2000-$3FFF.  PAGE2 selects Main (0) or Aux (1); on a RamWorks machine
 * the aux side is the $C073-selected bank (bank 0 is the video bank). */
static bool video_aux_access(uint16_t addr, bool is_write)
{
    if (sw_80store && addr >= 0x0400 && addr < 0x0800)
        return sw_page2;
    if (sw_80store && sw_hires && addr >= 0x2000 && addr < 0x4000)
        return sw_page2;
    return is_write ? sw_ramwrt : sw_ramrd;
}

/* $C050-$C057 and $C05E-$C05F are IOU switches triggered by BOTH reads
 * and writes (BIT/LDA $C05x is idiomatic). $C000-$C00F are write-only. */
static bool video_io_switch(uint16_t addr)
{
    switch (addr) {
    case 0xC050: sw_text = false; return true;
    case 0xC051: sw_text = true; return true;
    case 0xC052: sw_mix = false; return true;
    case 0xC053: sw_mix = true; return true;
    case 0xC054: sw_page2 = false; return true;
    case 0xC055: sw_page2 = true; return true;
    case 0xC056: sw_hires = false; return true;
    case 0xC057: sw_hires = true; return true;
    case 0xC05E: sw_an3_high = false; return true;
    case 0xC05F: sw_an3_high = true; return true;
    default: return false;
    }
}

static void lc_switch(uint16_t addr, bool is_read)
{
    /* Standard Apple IIe $C080-$C08F Language Card state machine */
    uint8_t low = (uint8_t)(addr & 0x0F);
    sw_lc_bank2 = (low & 0x08) == 0;
    uint8_t mode = low & 0x03;
    /* Read enable: modes 0 (RAM rd, no wr) and 3 (RAM rd+wr) */
    sw_lc_read = (mode == 0 || mode == 3);
    /* Write enable requires two consecutive reads of odd address (mode 1 or 3) */
    if (mode == 1 || mode == 3) {
        if (is_read) {
            if (sw_lc_prewrite)
                sw_lc_write = true;
            sw_lc_prewrite = true;
        }
    } else {
        sw_lc_write = false;
        sw_lc_prewrite = false;
    }
}

/* ---- Mockingboard: slot 4's 6522 + AY (A2-1074) ----
 *
 * --mockingboard answers the card the kernel's timer tier probes and the
 * boot chime plays; without it slot 4's $C400-$C40F is the floating bus
 * (reads $FF, writes dropped), which is what the physically empty slot
 * on our //e is.  --mb-trace logs every slot-4 access and decodes the AY
 * control bus: the AY's data bus is on VIA port A and its control bits
 * on port B (bit0 BC1, bit1 BDIR, bit2 /RESET) -- exactly how MAME's
 * a2bus_ayboard and the A2FPGA's hdl/mockingboard/mockingboard.sv wire
 * it.  A $C0FF write is the A2-982 program mark and prints as TICK (the
 * boot-chime rig marks its 60 Hz ticks with it).
 */
static bool mb;                          /* --mockingboard: the card is there */
static const char *mb_trace_path;
static FILE *mb_trace_f;
static uint8_t mb_via[16];               /* the VIA's register file */
static uint8_t mb_ay_reg;                /* the AY's latched register number */

static void mb_via_write(uint16_t addr, uint8_t val)
{
    uint8_t reg = (uint8_t)(addr & 0x0F);

    mb_via[reg] = val;
    if (reg == 0x00) {                   /* ORB drives the AY control bus */
        uint8_t ctrl = (uint8_t)(val & 0x07);

        if (!(ctrl & 0x04)) {            /* bit2 low: the AY in reset */
            mb_ay_reg = 0;
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY reset\n");
        } else if ((ctrl & 0x03) == 0x03) {  /* BDIR=1, BC1=1: latch */
            mb_ay_reg = mb_via[0x01];
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY latch %02X\n", mb_ay_reg);
        } else if ((ctrl & 0x03) == 0x02) {  /* BDIR=1, BC1=0: write */
            if (mb_trace_f)
                fprintf(mb_trace_f, "AY write %02X %02X\n", mb_ay_reg, mb_via[0x01]);
        }
    }
}


/* ---- WPU fast data plane device model (A2-3585 / A2-3592) ----
 * Opt-in slot-5 device (--wpu-fast): a 16-byte register mailbox at
 * $C0D0-$C0DF and a 256-byte burst-FIFO alias page at $C500-$C5FF with the
 * same protocol ordering, error statuses, per-module limits and result
 * semantics as a2wpuhil's FastPlane.  Without --wpu-fast these addresses
 * keep the previous plain-RAM/floating-bus behavior.  Used by the A2-3585
 * gate to execute the real 65C02 client against device semantics (no
 * pre-seeded STATUS/RESULT/FIFO RAM).  --wpu-fast-relaxed-limits lifts the
 * prototype input maxima to the model-only 16 KiB payload range while
 * keeping FIFO staging, length validation and result computation intact;
 * --wpu-fast-stall leaves valid jobs BUSY (never DONE/ERR) as a bounded-poll
 * negative control; --wpu-fast-trace logs mailbox accesses and EXEC summaries.
 */
#define WF_MAX_INPUT 16384
#define WF_MAX_OUTPUT 32768
#define WF_PROTO_MAX_INPUT 4096
#define WF_MOD_CRC32 0xA207u
#define WF_MOD_ADLER32 0xA260u
#define WF_MOD_RLE_C 0xA261u
#define WF_MOD_RLE_D 0xA262u
#define WF_MOD_SHA256 0x53u

static bool wf_enabled;
static bool wf_relaxed;
static bool wf_stall;
static const char *wf_trace_path;
static FILE *wf_trace_f;
static uint16_t wf_in_len;
static uint32_t wf_module_id;
static uint8_t wf_ctrl;
static uint8_t wf_status;
static uint32_t wf_result;
static uint8_t wf_in_buf[WF_MAX_INPUT];
static size_t wf_in_count;
static uint8_t wf_out_buf[WF_MAX_OUTPUT];
static size_t wf_out_count;
static size_t wf_out_pos;

static const uint32_t wf_sha_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static uint32_t wf_rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static void wf_sha_block(uint32_t h[8], const uint8_t blk[64])
{
    uint32_t w[64];
    for (size_t i = 0; i < 16; i++) {
        w[i] = ((uint32_t)blk[4 * i] << 24) |
               ((uint32_t)blk[4 * i + 1] << 16) |
               ((uint32_t)blk[4 * i + 2] << 8) |
               (uint32_t)blk[4 * i + 3];
    }
    for (size_t i = 16; i < 64; i++) {
        uint32_t s0 = wf_rotr(w[i - 15], 7) ^ wf_rotr(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = wf_rotr(w[i - 2], 17) ^ wf_rotr(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (size_t i = 0; i < 64; i++) {
        uint32_t s1 = wf_rotr(e, 6) ^ wf_rotr(e, 11) ^ wf_rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + s1 + ch + wf_sha_k[i] + w[i];
        uint32_t s0 = wf_rotr(a, 2) ^ wf_rotr(a, 13) ^ wf_rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

static void wf_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    size_t i = 0;
    while (i + 64 <= len) {
        wf_sha_block(h, data + i);
        i += 64;
    }
    uint8_t tail[128];
    size_t rem = len - i;
    memset(tail, 0, sizeof(tail));
    memcpy(tail, data + i, rem);
    tail[rem] = 0x80;
    size_t padlen = (rem + 1 <= 56) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8u;
    for (size_t j = 0; j < 8; j++)
        tail[padlen - 1 - j] = (uint8_t)(bits >> (8u * j));
    wf_sha_block(h, tail);
    if (padlen == 128)
        wf_sha_block(h, tail + 64);
    for (size_t j = 0; j < 8; j++) {
        out[4 * j] = (uint8_t)(h[j] >> 24);
        out[4 * j + 1] = (uint8_t)(h[j] >> 16);
        out[4 * j + 2] = (uint8_t)(h[j] >> 8);
        out[4 * j + 3] = (uint8_t)h[j];
    }
}

static bool wf_rle_encode(const uint8_t *in, size_t n, size_t *out_len)
{
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        uint8_t b = in[i];
        size_t run = 1;
        while (i + run < n && run < 255 && in[i + run] == b)
            run++;
        if (o + 2 > WF_MAX_OUTPUT)
            return false;
        wf_out_buf[o++] = (uint8_t)run;
        wf_out_buf[o++] = b;
        i += run;
    }
    *out_len = o;
    return true;
}

static bool wf_rle_decode(const uint8_t *in, size_t n, size_t *out_len)
{
    if (n % 2 != 0)
        return false;
    size_t o = 0;
    for (size_t i = 0; i < n; i += 2) {
        size_t run = in[i];
        if (o + run > WF_MAX_OUTPUT)
            return false;
        for (size_t k = 0; k < run; k++)
            wf_out_buf[o++] = in[i + 1];
    }
    *out_len = o;
    return true;
}

static bool wf_module_known(uint32_t id)
{
    return id == WF_MOD_CRC32 || id == WF_MOD_ADLER32 ||
           id == WF_MOD_RLE_C || id == WF_MOD_RLE_D ||
           id == WF_MOD_SHA256;
}

static size_t wf_module_max_input(uint32_t id)
{
    switch (id) {
    case WF_MOD_ADLER32:
        return 1020; /* 4-byte prefix + 1020; scratch starts at mem[1024] */
    case WF_MOD_RLE_C:
    case WF_MOD_RLE_D:
        return WF_PROTO_MAX_INPUT - 4; /* 4-byte prefix + 4092 = 4096 */
    default:
        return WF_PROTO_MAX_INPUT;
    }
}

static void wf_trace_exec(size_t fifo_len)
{
    if (!wf_trace_f)
        return;
    fprintf(wf_trace_f,
            "EXEC id=%08X in_len=%u fifo=%zu relaxed=%d status=%02X out=%zu result=%08X\n",
            wf_module_id, (unsigned)wf_in_len, fifo_len,
            wf_relaxed ? 1 : 0, wf_status, wf_out_count, wf_result);
}

static void wf_reset_data(void)
{
    wf_in_len = 0;
    wf_module_id = 0;
    wf_ctrl = 0;
    wf_status = 0;
    wf_result = 0;
    wf_in_count = 0;
    wf_out_count = 0;
    wf_out_pos = 0;
}

static void wf_fail(uint8_t code)
{
    wf_status = (uint8_t)(0x20u | (code & 0x1Fu));
    wf_result = 0;
    wf_out_count = 0;
    wf_out_pos = 0;
}

static void wf_execute(void)
{
    size_t n = wf_in_count;
    uint32_t id = wf_module_id;
    wf_in_count = 0; /* START consumes/clears the staged FIFO */
    wf_result = 0;
    wf_out_count = 0;
    wf_out_pos = 0;
    wf_status = 0;
    if (wf_in_len != n) {
        wf_fail(2); /* FastErrLength */
        wf_trace_exec(n);
        return;
    }
    if (!wf_module_known(id)) {
        wf_fail(1); /* FastErrNoModule */
        wf_trace_exec(n);
        return;
    }
    size_t max = wf_relaxed ? WF_MAX_INPUT : wf_module_max_input(id);
    if (n > WF_MAX_INPUT || n > max) {
        wf_fail(3); /* FastErrTooBig */
        wf_trace_exec(n);
        return;
    }
    if (wf_stall) {
        /* Bounded-poll negative control: stay BUSY forever (never DONE/ERR). */
        wf_status = 0x40;
        wf_trace_exec(n);
        return;
    }
    bool ok = true;
    switch (id) {
    case WF_MOD_CRC32:
        wf_result = (uint32_t)crc32(0L, wf_in_buf, (uInt)n);
        break;
    case WF_MOD_ADLER32:
        wf_result = (uint32_t)adler32(1L, wf_in_buf, (uInt)n);
        break;
    case WF_MOD_RLE_C:
        ok = wf_rle_encode(wf_in_buf, n, &wf_out_count);
        wf_result = ok ? (uint32_t)wf_out_count : 0;
        break;
    case WF_MOD_RLE_D:
        ok = wf_rle_decode(wf_in_buf, n, &wf_out_count);
        wf_result = ok ? (uint32_t)wf_out_count : 0;
        break;
    case WF_MOD_SHA256: {
        uint8_t d[32];
        wf_sha256(wf_in_buf, n, d);
        memcpy(wf_out_buf, d, sizeof(d));
        wf_out_count = sizeof(d);
        wf_result = (uint32_t)d[0] | ((uint32_t)d[1] << 8) |
                    ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
        break;
    }
    default:
        ok = false;
        break;
    }
    if (!ok) {
        wf_fail(4); /* FastErrBridge */
        wf_trace_exec(n);
        return;
    }
    wf_out_pos = 0;
    wf_status = 0x80; /* DONE */
    wf_trace_exec(n);
}

static uint8_t wf_read_reg(uint16_t addr)
{
    uint8_t off = (uint8_t)(addr - 0xC0D0);
    uint8_t v = 0;
    switch (off) {
    case 0: v = 0x57; break;
    case 1: v = 0x46; break;
    case 2: v = 0x01; break;
    case 3: v = 0x00; break;
    case 4: v = wf_status; break;
    case 5: v = wf_ctrl; break;
    case 6: v = (uint8_t)wf_in_len; break;
    case 7: v = (uint8_t)(wf_in_len >> 8); break;
    case 8: v = (uint8_t)wf_module_id; break;
    case 9: v = (uint8_t)(wf_module_id >> 8); break;
    case 10: v = (uint8_t)(wf_module_id >> 16); break;
    case 11: v = (uint8_t)(wf_module_id >> 24); break;
    case 12: v = (uint8_t)wf_result; break;
    case 13: v = (uint8_t)(wf_result >> 8); break;
    case 14: v = (uint8_t)(wf_result >> 16); break;
    case 15: v = (uint8_t)(wf_result >> 24); break;
    default: break;
    }
    if (wf_trace_f)
        fprintf(wf_trace_f, "R %04X %02X\n", addr, v);
    return v;
}

static void wf_write_reg(uint16_t addr, uint8_t val)
{
    uint8_t off = (uint8_t)(addr - 0xC0D0);
    if (wf_trace_f)
        fprintf(wf_trace_f, "W %04X %02X\n", addr, val);
    switch (off) {
    case 5:
        wf_ctrl = val;
        if (val & 0x01)
            wf_reset_data();
        else if (val & 0x02)
            wf_status &= (uint8_t)~(0x80u | 0x20u);
        else if (val & 0x80)
            wf_execute();
        break;
    case 6:
        wf_in_len = (uint16_t)((wf_in_len & 0xFF00u) | val);
        break;
    case 7:
        wf_in_len = (uint16_t)((wf_in_len & 0x00FFu) |
                               ((uint16_t)val << 8));
        break;
    case 8:
        wf_module_id = (wf_module_id & 0xFFFFFF00u) | val;
        break;
    case 9:
        wf_module_id = (wf_module_id & 0xFFFF00FFu) |
                       ((uint32_t)val << 8);
        break;
    case 10:
        wf_module_id = (wf_module_id & 0xFF00FFFFu) |
                       ((uint32_t)val << 16);
        break;
    case 11:
        wf_module_id = (wf_module_id & 0x00FFFFFFu) |
                       ((uint32_t)val << 24);
        break;
    default:
        break;
    }
}

static uint8_t wf_read_fifo(void)
{
    if (wf_out_pos < wf_out_count)
        return wf_out_buf[wf_out_pos++];
    return 0;
}

static void wf_write_fifo(uint8_t val)
{
    size_t cap = wf_relaxed ? WF_MAX_INPUT : WF_PROTO_MAX_INPUT;
    if (wf_in_count < cap)
        wf_in_buf[wf_in_count++] = val;
}

static uint8_t mem_read(uint16_t addr, bool isDbg)
{
    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);
    if (addr < 0x0200)
        return sw_altzp ? aux_ram[b][addr] : main_ram[addr];
    if (addr < 0xC000) {
        if (video_mmu && addr >= 0x0200)
            return video_aux_access(addr, false) ? aux_ram[b][addr] : main_ram[addr];
        return sw_ramrd ? aux_ram[b][addr] : main_ram[addr];
    }
    if (addr < 0xD000) {
        if (wf_enabled && addr >= 0xC0D0 && addr <= 0xC0DF)
            return wf_read_reg(addr);
        if (wf_enabled && addr >= 0xC500 && addr <= 0xC5FF)
            return wf_read_fifo();
        if (!isDbg && addr >= 0xC080 && addr <= 0xC08F) {
            lc_switch(addr, true);
            return 0x00;
        }
        if ((mb || mb_trace_f) && addr >= 0xC400 && addr <= 0xC40F) {
            uint8_t v = mb ? mb_via[addr & 0x0F] : 0xFF;   /* floating bus */

            if (mb_trace_f)
                fprintf(mb_trace_f, "R %04X %02X\n", addr, v);
            return v;
        }
        switch (addr) {
        case 0xC011: return sw_lc_bank2 ? 0x80 : 0x00;
        case 0xC012: return sw_lc_read ? 0x80 : 0x00;
        case 0xC013: return sw_ramrd ? 0x80 : 0x00;
        case 0xC014: return sw_ramwrt ? 0x80 : 0x00;
        case 0xC016: return sw_altzp ? 0x80 : 0x00;
        default: break;
        }
        if (video_mmu) {
            switch (addr) {
            case 0xC018: return sw_80store ? 0x80 : 0x00;
            case 0xC01A: return sw_text ? 0x80 : 0x00;
            case 0xC01B: return sw_mix ? 0x80 : 0x00;
            case 0xC01C: return sw_page2 ? 0x80 : 0x00;
            case 0xC01D: return sw_hires ? 0x80 : 0x00;
            case 0xC01F: return sw_80col ? 0x80 : 0x00;
            default: break;
            }
            if (!isDbg && video_io_switch(addr))
                return main_ram[addr];
        }
        return main_ram[addr];
    }
    /* $D000-$FFFF */
    if (!sw_lc_read)
        return rom_hi[addr - 0xD000];
    if (addr < 0xE000) {
        uint16_t off = addr - 0xD000;
        if (sw_altzp)
            return sw_lc_bank2 ? aux_lc_b2[b][off] : aux_lc_b1[b][off];
        return sw_lc_bank2 ? main_lc_b2[off] : main_lc_b1[off];
    }
    uint16_t off = addr - 0xE000;
    return sw_altzp ? aux_lc_hi[b][off] : main_lc_hi[off];
}

static void mem_write(uint16_t addr, uint8_t val)
{
    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);
    if (addr < 0x0200) {
        if (sw_altzp) aux_ram[b][addr] = val;
        else main_ram[addr] = val;
        return;
    }
    if (addr < 0xC000) {
        bool aux = (video_mmu && addr >= 0x0200)
                       ? video_aux_access(addr, true)
                       : sw_ramwrt;
        if (aux) aux_ram[b][addr] = val;
        else main_ram[addr] = val;
        return;
    }
    if (addr < 0xD000) {
        if (wf_enabled && addr >= 0xC0D0 && addr <= 0xC0DF) {
            wf_write_reg(addr, val);
            return;
        }
        if (wf_enabled && addr >= 0xC500 && addr <= 0xC5FF) {
            wf_write_fifo(val);
            return;
        }
        if (addr >= 0xC080 && addr <= 0xC08F) {
            lc_switch(addr, false);
            return;
        }
        if (addr == 0xC0FF && mb_trace_f) {
            fprintf(mb_trace_f, "TICK\n");     /* A2-982 program mark */
            return;
        }
        if ((mb || mb_trace_f) && addr >= 0xC400 && addr <= 0xC40F) {
            if (mb_trace_f)
                fprintf(mb_trace_f, "W %04X %02X\n", addr, val);
            if (mb)
                mb_via_write(addr, val);
            return;
        }
        if (video_mmu) {
            switch (addr) {
            case 0xC000: sw_80store = false; return;
            case 0xC001: sw_80store = true; return;
            case 0xC00C: sw_80col = false; return;
            case 0xC00D: sw_80col = true; return;
            case 0xC00E: return; /* ALTCHARSETOFF: not modeled */
            case 0xC00F: return; /* ALTCHARSETON: not modeled */
            default: break;
            }
            if (video_io_switch(addr))
                return;
        }
        switch (addr) {
        case 0xC002: sw_ramrd = false; break;
        case 0xC003: sw_ramrd = true; break;
        case 0xC004: sw_ramwrt = false; break;
        case 0xC005: sw_ramwrt = true; break;
        case 0xC008: sw_altzp = false; break;
        case 0xC009: sw_altzp = true; break;
        case 0xC073: sw_banksel = val; break;
        default: main_ram[addr] = val; break;
        }
        return;
    }
    /* $D000-$FFFF */
    if (!sw_lc_write)
        return;
    if (addr < 0xE000) {
        uint16_t off = addr - 0xD000;
        if (sw_altzp) {
            if (sw_lc_bank2) aux_lc_b2[b][off] = val;
            else aux_lc_b1[b][off] = val;
        } else {
            if (sw_lc_bank2) main_lc_b2[off] = val;
            else main_lc_b1[off] = val;
        }
        return;
    }
    uint16_t off = addr - 0xE000;
    if (sw_altzp) aux_lc_hi[b][off] = val;
    else main_lc_hi[off] = val;
}

static bool load_region(const char *spec)
{
    /* format: <region>:<addr>:<file>
     * regions: main, aux<N>, lcb1, lcb2, lchi, rom */
    char buf[512];
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *c1 = strchr(buf, ':');
    if (!c1) return false;
    *c1 = '\0';
    char *c2 = strchr(c1 + 1, ':');
    if (!c2) return false;
    *c2 = '\0';
    const char *region = buf;
    uint32_t addr = (uint32_t)strtoul(c1 + 1, NULL, 0);
    const char *path = c2 + 1;

    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "a2emu65: cannot open %s\n", path);
        return false;
    }
    int ch;
    while ((ch = fgetc(f)) != EOF && addr < 0x10000) {
        uint8_t v = (uint8_t)ch;
        if (strcmp(region, "main") == 0) {
            main_ram[addr] = v;
            if (addr >= 0x0100 && addr < 0x0200)
                main_page1_loaded[addr - 0x0100] = true;
        } else if (strncmp(region, "aux", 3) == 0) {
            unsigned bk = (unsigned)strtoul(region + 3, NULL, 0) & (MAX_AUX_BANKS - 1);
            aux_ram[bk][addr] = v;
        } else if (strcmp(region, "lcb1") == 0 && addr >= 0xD000 && addr < 0xE000) {
            main_lc_b1[addr - 0xD000] = v;
        } else if (strcmp(region, "lcb2") == 0 && addr >= 0xD000 && addr < 0xE000) {
            main_lc_b2[addr - 0xD000] = v;
        } else if (strcmp(region, "lchi") == 0 && addr >= 0xE000) {
            main_lc_hi[addr - 0xE000] = v;
        } else if (strcmp(region, "rom") == 0 && addr >= 0xD000) {
            rom_hi[addr - 0xD000] = v;
        }
        addr++;
    }
    fclose(f);
    return true;
}

static void dump_region(const char *spec)
{
    char buf[256];
    strncpy(buf, spec, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *c1 = strchr(buf, ':');
    if (!c1) return;
    *c1 = '\0';
    char *c2 = strchr(c1 + 1, ':');
    if (!c2) return;
    *c2 = '\0';
    const char *region = buf;
    uint32_t addr = (uint32_t)strtoul(c1 + 1, NULL, 0);
    uint32_t len = (uint32_t)strtoul(c2 + 1, NULL, 0);

    printf("%s:$%04X:", region, addr);
    for (uint32_t i = 0; i < len && addr + i < 0x10000; i++) {
        uint16_t a = (uint16_t)(addr + i);
        uint8_t v = 0;
        if (strcmp(region, "main") == 0) v = main_ram[a];
        else if (strncmp(region, "aux", 3) == 0)
            v = aux_ram[strtoul(region + 3, NULL, 0) & (MAX_AUX_BANKS - 1)][a];
        else if (strcmp(region, "lcb1") == 0 && a >= 0xD000 && a < 0xE000) v = main_lc_b1[a - 0xD000];
        else if (strcmp(region, "lcb2") == 0 && a >= 0xD000 && a < 0xE000) v = main_lc_b2[a - 0xD000];
        else if (strcmp(region, "lchi") == 0 && a >= 0xE000) v = main_lc_hi[a - 0xE000];
        printf(" %02X", v);
    }
    printf("\n");
}

/* Profile the pre-step mapping. LC $E000+ is shared by both LC banks. */
enum { MAIN, LCB1, LCB2, LCHI, ROM, AUX };
#define PROFILE_REGIONS (AUX + 4 * MAX_AUX_BANKS)

static unsigned profile_region(uint16_t pc)
{
    unsigned aux = AUX + 4 * (sw_banksel & (MAX_AUX_BANKS - 1));
    if (pc < 0xD000) {
        bool mapped = pc < 0x0200
                          ? sw_altzp
                          : pc < 0xC000 && (video_mmu ? video_aux_access(pc, false)
                                                     : sw_ramrd);
        return mapped ? aux : MAIN;
    }
    if (!sw_lc_read)
        return ROM;
    unsigned lc = pc >= 0xE000 ? LCHI : sw_lc_bank2 ? LCB2 : LCB1;
    return sw_altzp ? aux + lc : lc;
}

static void profile_name(char *name, size_t size, unsigned region, unsigned pc)
{
    static const char *const names[] = {"main", "lcb1", "lcb2", "lchi", "rom"};
    if (region < AUX) {
        snprintf(name, size, "%s:$%04X", names[region], pc);
    } else {
        unsigned lc = (region - AUX) % 4;
        snprintf(name, size, "aux%u%s%s:$%04X", (region - AUX) / 4,
                 lc ? "-" : "", lc ? names[lc] : "", pc);
    }
}

/* The pprof profile.proto uses varints and length-delimited records here.
 * Every message below fits in 64 bytes (including its outer field header). */
static void proto_uint(uint8_t **out, uint64_t value)
{
    while (value >= 128) {
        *(*out)++ = (uint8_t)(value | 128);
        value >>= 7;
    }
    *(*out)++ = (uint8_t)value;
}

static void proto_field(uint8_t **out, unsigned field, uint64_t value)
{
    proto_uint(out, field << 3);
    proto_uint(out, value);
}

static bool proto_record(gzFile file, unsigned field, const void *data, unsigned size)
{
    uint8_t header[16], *end = header;
    proto_uint(&end, (field << 3) | 2);
    proto_uint(&end, size);
    unsigned length = (unsigned)(end - header);
    return gzwrite(file, header, length) == (int)length &&
           (!size || gzwrite(file, data, size) == (int)size);
}

static bool profile_sample(gzFile file, unsigned id, uint64_t address,
                           uint64_t cycles, const char *name)
{
    uint8_t buf[64], *end = buf;
    /* Sample.location_id and Sample.value use unpacked repeated varints. */
    proto_field(&end, 1, id);
    proto_field(&end, 2, cycles);
    if (!proto_record(file, 2, buf, end - buf))
        return false;

    end = buf;
    proto_field(&end, 1, id);               /* Location.id */
    proto_field(&end, 3, address);          /* Location.address */
    *end++ = (4 << 3) | 2;                  /* Location.line */
    uint8_t line[16], *line_end = line;
    proto_field(&line_end, 1, id);          /* Line.function_id */
    proto_uint(&end, line_end - line);
    memcpy(end, line, line_end - line);
    end += line_end - line;
    if (!proto_record(file, 4, buf, end - buf))
        return false;

    end = buf;
    proto_field(&end, 1, id);               /* Function.id */
    proto_field(&end, 2, id + 1);           /* Function.name */
    return proto_record(file, 5, buf, end - buf) &&
           proto_record(file, 6, name, strlen(name));
}

static bool write_profile(const char *path, bool json, uint64_t **counts, uint64_t total)
{
    FILE *out = json ? fopen(path, "w") : NULL;
    gzFile compressed = json ? NULL : gzopen(path, "wb1");
    if (!out && !compressed)
        return false;

    bool ok;
    if (json) {
        ok = fprintf(out, "{\"cycles\":%" PRIu64 ",\"samples\":[", total) >= 0;
    } else {
        const uint8_t value_type[] = {8, 1, 16, 1}; /* cycles as type and unit */
        ok = proto_record(compressed, 6, "", 0) &&
             proto_record(compressed, 6, "cycles", 6) &&
             proto_record(compressed, 1, value_type, sizeof(value_type));
    }

    unsigned id = 0;
    for (unsigned region = 0; ok && region < PROFILE_REGIONS; region++) {
        if (!counts[region])
            continue;
        for (unsigned pc = 0; ok && pc < 65536; pc++) {
            uint64_t cycles = counts[region][pc];
            if (!cycles)
                continue;
            char name[32];
            profile_name(name, sizeof(name), region, pc);
            if (json) {
                ok = fprintf(out, "%s{\"location\":\"%s\",\"cycles\":%" PRIu64 "}",
                             id ? "," : "", name, cycles) >= 0;
                id++;
            } else {
                ok = profile_sample(compressed, ++id, (region << 16) | pc, cycles, name);
            }
        }
    }

    if (json) {
        if (fputs("]}\n", out) == EOF || ferror(out))
            ok = false;
        if (fclose(out) != 0)
            ok = false;
    } else if (gzclose(compressed) != Z_OK) {
        ok = false;
    }
    return ok;
}

int main(int argc, char **argv)
{
    uint16_t entry_pc = 0x4000;
    uint16_t halt_pc = 0xFFFF;
    uint64_t max_cycles = 100000;
    int64_t irq_at = -1;
    int64_t irq_latch_at = -1;
    bool irq_latched = false;
    bool trace = false;
    bool halt_on_brk = true;
    const char *profile_path = NULL;
    bool profile_json = false;
    uint64_t *profile_counts[PROFILE_REGIONS];
    const char *dumps[16];
    int ndumps = 0;

    /* Default ROM reset/IRQ vectors -> $FFFF halt sentinel */
    rom_hi[0x2FFC] = 0x00; rom_hi[0x2FFD] = 0x40;
    rom_hi[0x2FFE] = 0xFF; rom_hi[0x2FFF] = 0xFF;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--load") == 0 && i + 1 < argc) {
            if (!load_region(argv[++i])) return 1;
        } else if (strcmp(argv[i], "--pc") == 0 && i + 1 < argc) {
            entry_pc = (uint16_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--halt-pc") == 0 && i + 1 < argc) {
            halt_pc = (uint16_t)strtoul(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--max-cycles") == 0 && i + 1 < argc) {
            max_cycles = strtoull(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--irq-at") == 0 && i + 1 < argc) {
            irq_at = strtoll(argv[++i], NULL, 0);
            halt_on_brk = false;
        } else if (strcmp(argv[i], "--irq-latch-at") == 0 && i + 1 < argc) {
            irq_latch_at = strtoll(argv[++i], NULL, 0);
        } else if (strcmp(argv[i], "--video-mmu") == 0) {
            video_mmu = true;
        } else if (strcmp(argv[i], "--dump-switch-state") == 0) {
            dump_switch_state = true;
        } else if (strcmp(argv[i], "--lc-ram") == 0) {
            sw_lc_read = true;
            sw_lc_write = true;
        } else if (strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
            profile_path = argv[++i];
            size_t len = strlen(profile_path);
            profile_json = len >= 5 && strcmp(profile_path + len - 5, ".json") == 0;
            if (!profile_json && (len < 6 || strcmp(profile_path + len - 6, ".pb.gz") != 0)) {
                fprintf(stderr, "a2emu65: --profile requires a .json or .pb.gz path\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--trace") == 0) {
            trace = true;
        } else if (strcmp(argv[i], "--dump") == 0 && i + 1 < argc && ndumps < 16) {
            dumps[ndumps++] = argv[++i];
        } else if (strcmp(argv[i], "--mockingboard") == 0) {
            mb = true;
        } else if (strcmp(argv[i], "--mb-trace") == 0 && i + 1 < argc) {
            mb_trace_path = argv[++i];
        } else if (strcmp(argv[i], "--wpu-fast") == 0) {
            wf_enabled = true;
        } else if (strcmp(argv[i], "--wpu-fast-relaxed-limits") == 0) {
            wf_enabled = true;
            wf_relaxed = true;
        } else if (strcmp(argv[i], "--wpu-fast-stall") == 0) {
            wf_enabled = true;
            wf_stall = true;
        } else if (strcmp(argv[i], "--wpu-fast-trace") == 0 && i + 1 < argc) {
            wf_enabled = true;
            wf_trace_path = argv[++i];
        } else {
            fprintf(stderr, "usage: a2emu65 --load <region>:<addr>:<file> --pc <addr> [--lc-ram] [--video-mmu] [--irq-at <cyc>] [--irq-latch-at <cyc>] [--dump-switch-state] [--max-cycles <N>] [--halt-pc <addr>] [--trace] [--profile <out.json|out.pb.gz>] [--dump <region>:<addr>:<len>] [--mockingboard] [--mb-trace <file>] [--wpu-fast] [--wpu-fast-relaxed-limits] [--wpu-fast-stall] [--wpu-fast-trace <file>]\n");
            return 2;
        }
    }

    if (mb_trace_path) {
        mb_trace_f = fopen(mb_trace_path, "w");
        if (!mb_trace_f) {
            fprintf(stderr, "a2emu65: cannot write %s\n", mb_trace_path);
            return 2;
        }
    }
    if (wf_trace_path) {
        wf_trace_f = fopen(wf_trace_path, "w");
        if (!wf_trace_f) {
            fprintf(stderr, "a2emu65: cannot write %s\n", wf_trace_path);
            return 2;
        }
        fprintf(wf_trace_f, "WF_MODE relaxed=%d\n", wf_relaxed ? 1 : 0);
    }

    /* Plant RTS sentinel $FFFF on stack at $01FE/$01FF (SP=$FD) and
       $0101/$0102 (SP=$00), unless the program loaded those page-1 bytes. */
    rom_hi[0x2FFC] = (uint8_t)(entry_pc & 0xFF);
    rom_hi[0x2FFD] = (uint8_t)(entry_pc >> 8);
    if (!main_page1_loaded[0x00FE]) main_ram[0x01FE] = 0xFF;
    if (!main_page1_loaded[0x00FF]) main_ram[0x01FF] = 0xFF;
    if (!main_page1_loaded[0x0001]) main_ram[0x0101] = 0xFF;
    if (!main_page1_loaded[0x0002]) main_ram[0x0102] = 0xFF;

    VrEmu6502 *cpu = vrEmu6502New(CPU_W65C02, mem_read, mem_write);
    if (!cpu) {
        fprintf(stderr, "a2emu65: cannot allocate CPU\n");
        return 1;
    }
    /* vrEmu6502New() resets to deterministic A/X/Y=0, SP=$FD, P=$34.
       Enter --pc directly without ticking the reset vector: under --lc-ram
       the reset vector reads zeroed LC RAM as $0000 and executing BRK there
       would clobber page-1 memory before entry. */
    vrEmu6502SetPC(cpu, entry_pc);

    uint64_t cycles = 0;
    const char *reason = "MAX_CYCLES";
    char dis[64];
    if (profile_path)
        memset(profile_counts, 0, sizeof(profile_counts));

    while (cycles < max_cycles) {
        uint16_t pc = vrEmu6502GetPC(cpu);
        if (pc == halt_pc || pc == 0x0000) {
            reason = (pc == halt_pc) ? "HALT_PC" : "RTS_SENTINEL";
            break;
        }
        uint8_t op = mem_read(pc, true);
        if (halt_on_brk && op == 0x00) {
            reason = "BRK";
            break;
        }
        if (trace) {
            vrEmu6502DisassembleInstruction(cpu, pc, sizeof(dis), dis, NULL, NULL);
            printf("%6llu  $%04X  %-18s  A=%02X X=%02X Y=%02X SP=%02X P=%02X  R=%c W=%c ZP=%c LC=%s%c B=%02X\n",
                   (unsigned long long)cycles, pc, dis,
                   vrEmu6502GetAcc(cpu), vrEmu6502GetX(cpu), vrEmu6502GetY(cpu),
                   vrEmu6502GetStackPointer(cpu), vrEmu6502GetStatus(cpu),
                   sw_ramrd ? 'A' : 'M', sw_ramwrt ? 'A' : 'M', sw_altzp ? 'A' : 'M',
                   sw_lc_read ? (sw_lc_bank2 ? "B2" : "B1") : "RO",
                   sw_lc_write ? 'W' : '-', sw_banksel);
        }
        if (irq_latch_at >= 0 && (int64_t)cycles >= irq_latch_at)
            irq_latched = true;
        if (irq_latched) {
            *vrEmu6502Int(cpu) = IntRequested;
        } else if (irq_at >= 0 && (int64_t)cycles >= irq_at) {
            *vrEmu6502Int(cpu) = IntRequested;
            irq_at = -1;
        } else {
            *vrEmu6502Int(cpu) = IntCleared;
        }
        if (profile_path) {
            unsigned region = profile_region(pc);
            uint64_t *counts = profile_counts[region];
            if (!counts) {
                counts = calloc(65536, sizeof(*counts));
                if (!counts) {
                    fprintf(stderr, "a2emu65: cannot allocate profile histogram\n");
                    return 1;
                }
                profile_counts[region] = counts;
            }
            uint8_t ticks = vrEmu6502InstCycle(cpu);
            counts[pc] += ticks;
            cycles += ticks;
        } else {
            cycles += vrEmu6502InstCycle(cpu);
        }
        /* A latched IRQ is a level held until the CPU accepts it. Resolve the
         * active vector through the current memory map at acceptance time,
         * since guests may switch ALTZP or Language Card banks at runtime. */
        if (irq_latched) {
            uint16_t irq_vec = (uint16_t)(mem_read(0xFFFE, true) |
                                          ((uint16_t)mem_read(0xFFFF, true) << 8));
            if (vrEmu6502GetPC(cpu) == irq_vec) {
                irq_latched = false;
                irq_latch_at = -1; /* fire once; later iterations keep line clear */
                *vrEmu6502Int(cpu) = IntCleared;
            }
        }
    }

    printf("HALT=%s cycles=%llu PC=$%04X A=$%02X X=$%02X Y=$%02X SP=$%02X P=$%02X R=%c W=%c ZP=%c LC=%s%c B=$%02X\n",
           reason, (unsigned long long)cycles, vrEmu6502GetPC(cpu),
           vrEmu6502GetAcc(cpu), vrEmu6502GetX(cpu), vrEmu6502GetY(cpu),
           vrEmu6502GetStackPointer(cpu), vrEmu6502GetStatus(cpu),
           sw_ramrd ? 'A' : 'M', sw_ramwrt ? 'A' : 'M', sw_altzp ? 'A' : 'M',
           sw_lc_read ? (sw_lc_bank2 ? "B2" : "B1") : "RO",
           sw_lc_write ? 'W' : '-', sw_banksel);

    if (dump_switch_state) {
        printf("VIDEO_MMU=%d 80STORE=%d PAGE2=%d DISPLAY_PAGE2=%d HIRES=%d "
               "TEXT=%d MIX=%d COL80=%d AN3HIGH=%d RAMRD=%d RAMWRT=%d "
               "ALTZP=%d BANKSEL=$%02X\n",
               video_mmu ? 1 : 0, sw_80store ? 1 : 0, sw_page2 ? 1 : 0,
               (sw_page2 && !sw_80store) ? 1 : 0, sw_hires ? 1 : 0,
               sw_text ? 1 : 0, sw_mix ? 1 : 0, sw_80col ? 1 : 0,
               sw_an3_high ? 1 : 0, sw_ramrd ? 1 : 0, sw_ramwrt ? 1 : 0,
               sw_altzp ? 1 : 0, sw_banksel & (MAX_AUX_BANKS - 1));
    }
    for (int i = 0; i < ndumps; i++)
        dump_region(dumps[i]);

    vrEmu6502Destroy(cpu);
    if (wf_trace_f)
        fclose(wf_trace_f);
    if (profile_path) {
        bool ok = write_profile(profile_path, profile_json, profile_counts, cycles);
        for (unsigned i = 0; i < PROFILE_REGIONS; i++)
            free(profile_counts[i]);
        if (!ok) {
            fprintf(stderr, "a2emu65: cannot write profile %s\n", profile_path);
            return 1;
        }
    }
    return 0;
}
