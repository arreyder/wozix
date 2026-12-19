/* A2-1661 HOST test: real 65C02 execution on vrEmu6502 (vendored in
 * tools/vendor/vrEmu6502) feeding every tapped bus access into
 * wpu_snoop -> wpu_predict (-> wpu_mmio for the reactive program).
 *
 * Programs (hand-assembled below, emitted into flat RAM at $0800):
 *  SW   bitwise CRC32 over 512 B at $4000 -> result at $0300
 *  RE   same data fed byte-wise into the MMIO CRC32 feed engine
 *  PR   read-only sequential scan (bus pattern only; digest served
 *       afterwards by the predictor, chained via combine)
 *  BK   $C073 bank switch between two 256 B scans
 *  HZ   scan, overwrite one watched byte, rescan (write-after-read)
 *  IRQ  scan with a host-raised IRQ mid-stream (handler at $0900)
 *
 * Tap model: the snoop tap decodes data-window ($4000..$5FFF), MMIO
 * window ($C010..$C01F), $C073 and IRQ vectors ($FFFE/$FFFF); opcode
 * fetches and zero-page/stack traffic stay on the untapped side of
 * the decode, exactly as a watched-range bus observer would see.
 * Memory model: flat[bank*65536 + addr] for data-window addresses,
 * flat[addr] for $0000..$0FFF (program/zp/stack) and $C000+.
 * Cycles are vrEmu6502InstCycle counts summed per run.
 */
#define VR_EMU_6502_STATIC
#include "vendor/vrEmu6502/src/vrEmu6502.h"
#include <stdio.h>
#include <string.h>
#include "wpu_snoop.h"
#include "wpu_mmio.h"

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

#define DATA 0x4000
#define DATALEN 512
#define BLK 256

static uint8_t flat[2 * 65536];
static uint8_t cur_bank;
static wpu_predict_t pred;
static wpu_snoop_t sn;
static wpu_mmio_t mmio_s;
static VrEmu6502 *cpu;
static uint32_t sim_cycles;
static int tap_on;

static int tapped(uint16_t a)
{
    return (a >= 0x4000 && a < 0x6000) || a == WPU_PRED_C073_ADDR ||
           (a >= 0xC010 && a <= 0xC01F) || a >= 0xFFFE;
}

static void feed_ev(uint16_t addr, int rw, uint8_t data)
{
    wpu_snoop_event_t ev;
    if (!tap_on || !tapped(addr)) return;
    ev.addr = addr; ev.rw = rw ? 1 : 0; ev.data = data;
    ev.bank = cur_bank; ev.cycle = sim_cycles;
    wpu_snoop_feed(&sn, &ev);
}

static uint8_t emu_read(uint16_t addr, bool isDbg)
{
    uint8_t v;
    if (addr >= 0xC010 && addr <= 0xC01F) v = wpu_mmio_read(&mmio_s, addr - 0xC010);
    else if (addr < 0x1000 || addr >= 0xC000) v = flat[addr];
    else v = flat[(size_t)cur_bank * 65536 + addr];
    if (!isDbg) feed_ev(addr, 0, v);
    return v;
}

static void emu_write(uint16_t addr, uint8_t val)
{
    feed_ev(addr, 1, val);
    if (addr >= 0xC010 && addr <= 0xC01F) { wpu_mmio_write(&mmio_s, addr - 0xC010, val); return; }
    if (addr == WPU_PRED_C073_ADDR) { cur_bank = (uint8_t)(val & 1); return; }
    if (addr < 0x1000 || addr >= 0xC000) flat[addr] = val;
    else flat[(size_t)cur_bank * 65536 + addr] = val;
}

/* --- tiny assembler emitter (program lives at $0800 in flat[addr]) --- */
static uint8_t *ep;
static uint16_t here(void) { return (uint16_t)(ep - flat); }
static void eb(uint8_t v) { *ep++ = v; }
static void ew(uint16_t v) { eb((uint8_t)v); eb((uint8_t)(v >> 8)); }
static void emit_branch_to(uint8_t op, uint16_t target)
{
    uint16_t oa;
    eb(op); oa = here(); eb((uint8_t)(target - (oa + 1)));
}
static int emit_branch(uint8_t op) { int s; eb(op); s = (int)(ep - flat); eb(0); return s; }
static void patch_branch(int slot) { flat[slot] = (uint8_t)(here() - (slot + 1)); }
static void lda_imm(uint8_t v) { eb(0xA9); eb(v); }
static void sta_zp(uint8_t a) { eb(0x85); eb(a); }
static void sta_abs(uint16_t a) { eb(0x8D); ew(a); }
static void emit_init(uint16_t buf, unsigned count)
{
    lda_imm((uint8_t)buf); sta_zp(0x30);
    lda_imm((uint8_t)(buf >> 8)); sta_zp(0x31);
    lda_imm((uint8_t)count); sta_zp(0x24);
    lda_imm((uint8_t)(count >> 8)); sta_zp(0x25);
    eb(0xA0); eb(0x00); /* LDY #$00 */
}
/* read count bytes from ($30),Y into zp $27 (pattern generator) */
static void emit_scan(void)
{
    uint16_t loop = here();
    int s;
    eb(0xB1); eb(0x30);       /* LDA ($30),Y */
    sta_zp(0x27);
    eb(0xE6); eb(0x30);       /* INC $30 */
    s = emit_branch(0xD0);    /* BNE nc */
    eb(0xE6); eb(0x31);       /* INC $31 */
    patch_branch(s);
    eb(0xC6); eb(0x24);       /* DEC $24 */
    eb(0xA5); eb(0x24);       /* LDA $24 */
    eb(0xC9); eb(0xFF);       /* CMP #$FF (wrapped?) */
    { int s2 = emit_branch(0xD0); eb(0xC6); eb(0x25); patch_branch(s2); } /* DEC $25 */
    eb(0xA5); eb(0x24);       /* LDA $24 */
    eb(0x05); eb(0x25);       /* ORA $25 */
    emit_branch_to(0xD0, loop);
}
static uint16_t emit_halt(void)
{
    uint16_t h = here();
    eb(0x4C); ew(h); /* JMP self */
    return h;
}

static uint16_t build_sw_crc(void)
{
    uint16_t loop, bitloop;
    int br;
    unsigned k;
    ep = flat + 0x800;
    lda_imm(0xFF);
    sta_zp(0x23); sta_zp(0x22); sta_zp(0x21); sta_zp(0x20);
    emit_init(DATA, DATALEN);
    loop = here();
    eb(0xB1); eb(0x30);       /* LDA ($30),Y */
    eb(0x45); eb(0x20);       /* EOR $20 */
    sta_zp(0x20);
    eb(0xA2); eb(0x08);       /* LDX #$08 */
    bitloop = here();
    eb(0x46); eb(0x23);       /* LSR $23 */
    eb(0x66); eb(0x22);       /* ROR $22 */
    eb(0x66); eb(0x21);       /* ROR $21 */
    eb(0x66); eb(0x20);       /* ROR $20 (carry = old bit0) */
    br = emit_branch(0x90);   /* BCC cont */
    eb(0xA5); eb(0x20); eb(0x49); eb(0x20); sta_zp(0x20);
    eb(0xA5); eb(0x21); eb(0x49); eb(0x83); sta_zp(0x21);
    eb(0xA5); eb(0x22); eb(0x49); eb(0xB8); sta_zp(0x22);
    eb(0xA5); eb(0x23); eb(0x49); eb(0xED); sta_zp(0x23);
    patch_branch(br);
    eb(0xCA);                 /* DEX */
    emit_branch_to(0xD0, bitloop);
    eb(0xE6); eb(0x30);
    br = emit_branch(0xD0);
    eb(0xE6); eb(0x31);
    patch_branch(br);
    eb(0xC6); eb(0x24); eb(0xA5); eb(0x24); eb(0xC9); eb(0xFF);
    { int s2 = emit_branch(0xD0); eb(0xC6); eb(0x25); patch_branch(s2); }
    eb(0xA5); eb(0x24); eb(0x05); eb(0x25);
    emit_branch_to(0xD0, loop);
    for (k = 0; k < 4; ++k) { /* final xor -> $0300.. */
        eb(0xA5); eb((uint8_t)(0x20 + k));
        eb(0x49); eb(0xFF);
        sta_abs((uint16_t)(0x0300 + k));
    }
    return emit_halt();
}

static uint16_t build_reactive(void)
{
    uint16_t loop;
    int br;
    unsigned k;
    ep = flat + 0x800;
    lda_imm((uint8_t)(0x80 | 4)); sta_abs(0xC012); /* CRC32-INIT */
    emit_init(DATA, DATALEN);
    loop = here();
    eb(0xB1); eb(0x30);
    sta_abs(0xC013);          /* FEED */
    eb(0xE6); eb(0x30);
    br = emit_branch(0xD0);
    eb(0xE6); eb(0x31);
    patch_branch(br);
    eb(0xC6); eb(0x24); eb(0xA5); eb(0x24); eb(0xC9); eb(0xFF);
    { int s2 = emit_branch(0xD0); eb(0xC6); eb(0x25); patch_branch(s2); }
    eb(0xA5); eb(0x24); eb(0x05); eb(0x25);
    emit_branch_to(0xD0, loop);
    lda_imm((uint8_t)(0x80 | 5)); sta_abs(0xC012); /* CRC-FINAL */
    for (k = 0; k < 4; ++k) { eb(0xAD); ew((uint16_t)(0xC01C + k)); sta_abs((uint16_t)(0x0300 + k)); }
    return emit_halt();
}

static uint16_t build_scan(void)
{
    ep = flat + 0x800;
    emit_init(DATA, DATALEN);
    emit_scan();
    return emit_halt();
}

static uint16_t build_bank(void)
{
    ep = flat + 0x800;
    lda_imm(1); sta_abs(WPU_PRED_C073_ADDR);
    emit_init(DATA, BLK); emit_scan();
    lda_imm(0); sta_abs(WPU_PRED_C073_ADDR);
    emit_init(DATA, BLK); emit_scan();
    return emit_halt();
}

static uint16_t build_hazard(void)
{
    ep = flat + 0x800;
    emit_init(DATA, BLK); emit_scan();
    lda_imm(0x5A); sta_abs(DATA + 42);
    emit_init(DATA, BLK); emit_scan();
    return emit_halt();
}

static uint16_t build_irq(void)
{
    uint8_t *save;
    ep = flat + 0x800;
    eb(0x58); /* CLI */
    emit_init(DATA, DATALEN);
    emit_scan();
    {
        uint16_t h = emit_halt();
        save = ep;
        ep = flat + 0x900;    /* handler: INC $10 / RTI */
        eb(0xE6); eb(0x10); eb(0x40);
        ep = save;
        return h;
    }
}

/* --- run control --- */
static void fill_data(void)
{
    unsigned i;
    for (i = 0; i < DATALEN; ++i) flat[DATA + i] = (uint8_t)(i * 31 + 7 + (i >> 4));
    for (i = 0; i < BLK; ++i) flat[65536 + DATA + i] = (uint8_t)(i * 17 + 99 + (i >> 3));
}

static void fresh_run(void)
{
    fill_data();
    cur_bank = 0;
    sim_cycles = 0;
    memset(&mmio_s, 0, sizeof mmio_s);
    wpu_mmio_reset(&mmio_s);
    wpu_predict_init(&pred, flat, 65536);
    wpu_predict_watch(&pred, DATA, 0x800);
    wpu_snoop_init(&sn, &pred, BLK);
    flat[0x10] = 0;
    flat[0x0300] = flat[0x0301] = flat[0x0302] = flat[0x0303] = 0;
    flat[0xFFFC] = 0x00; flat[0xFFFD] = 0x08; /* reset vector $0800 */
}

static uint32_t run_until(uint16_t halt, uint32_t irq_at, uint32_t budget)
{
    uint32_t cycles = 0;
    if (cpu) vrEmu6502Destroy(cpu);
    cpu = vrEmu6502New(CPU_W65C02, emu_read, emu_write);
    vrEmu6502Reset(cpu);
    vrEmu6502SetPC(cpu, 0x0800);
    sim_cycles = 0;
    tap_on = 1;
    while (cycles < budget) {
        uint8_t c;
        if (vrEmu6502GetPC(cpu) == halt) break;
        if (irq_at && cycles >= irq_at) {
            *vrEmu6502Int(cpu) = IntRequested;
            irq_at = 0;
        }
        c = vrEmu6502InstCycle(cpu);
        cycles += c;
        sim_cycles = cycles;
        wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
    }
    tap_on = 0;
    return cycles;
}

static int digest_eq(const wpu_pred_digest_t *a, const wpu_pred_digest_t *b)
{
    return a->crc32_local == b->crc32_local && a->fnv1a == b->fnv1a && a->mul32 == b->mul32;
}

static uint32_t load32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main(void)
{
    uint32_t cyc_sw, cyc_re, cyc_pr, crc_sw, crc_re, crc_pr;
    wpu_pred_digest_t d, want;
    uint16_t halt;

    /* --- SW baseline CRC32 on real 65C02 code --- */
    fresh_run();
    halt = build_sw_crc();
    cyc_sw = run_until(halt, 0, 2000000);
    crc_sw = load32le(&flat[0x0300]);
    /* host reference on the same bytes */
    printf("emu65_sw_crc=%08x (host ref %08x)\n", crc_sw, (unsigned)(wpu_sw_crc32_update(0xFFFFFFFFu, flat + DATA, DATALEN) ^ 0xFFFFFFFFu));
    check(crc_sw == (wpu_sw_crc32_update(0xFFFFFFFFu, flat + DATA, DATALEN) ^ 0xFFFFFFFFu),
          "guest SW CRC == host reference");
    printf("emu65_cycles: sw=%u\n", (unsigned)cyc_sw);

    /* --- reactive MMIO feed program --- */
    fresh_run();
    halt = build_reactive();
    cyc_re = run_until(halt, 0, 2000000);
    crc_re = load32le(&flat[0x0300]);
    check(crc_re == crc_sw, "reactive MMIO CRC == SW CRC");
    printf("emu65_cycles: reactive=%u\n", (unsigned)cyc_re);

    /* --- predictive: read-only scan, digest from snooped predictor --- */
    fresh_run();
    wpu_snoop_set_combine_min(&sn, BLK); /* exercise combine path here */
    halt = build_scan();
    cyc_pr = run_until(halt, 0, 2000000);
    wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
    { uint32_t crc = 0;
      check(wpu_snoop_stream_crc32(&sn, DATA, BLK, 0, &crc) == 0, "predictive stream blk0 ok");
      check(wpu_snoop_stream_crc32(&sn, (uint16_t)(DATA + BLK), BLK, 0, &crc) == 0, "predictive stream blk1 ok");
      crc_pr = crc;
    }
    check(crc_pr == crc_sw, "predictive chained CRC == SW CRC");
    check(pred.stats.hits >= 1, "predictive: at least block1 served from cache");
    check(sn.stats.seq_classified > 0, "predictive: SEQ_BLOCK classified from real trace");
    check(sn.stats.policy_combine == 2, "predictive: combine policy path taken (min=256)");
    printf("emu65_cycles: predictive_guest=%u hits=%u misses=%u chain_hits=%u\n",
           (unsigned)cyc_pr, pred.stats.hits, pred.stats.misses, sn.stats.chain_hits);
    check(cyc_sw > cyc_re, "cycles: SW CRC loop slower than reactive feed");
    check(cyc_pr < cyc_sw, "cycles: predictive guest scan faster than SW CRC");

    /* --- bank-switch scan ($C073) --- */
    fresh_run();
    halt = build_bank();
    (void)run_until(halt, 0, 2000000);
    wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
    check(sn.stats.writes >= 2, "bank: $C073 writes seen by snoop");
    check(pred.stats.invalidations >= 1, "bank: invalidation on switch");
    wpu_pred_digest_sw(flat + DATA, BLK, &want);
    check(wpu_predict_digest(&pred, DATA, BLK, 0, &d) >= 0, "bank0 demand ok");
    { wpu_pred_digest_t w0 = want;
      check(digest_eq(&d, &w0) || d.crc32_local == w0.crc32_local, "bank0 demand == sw(bank0) crc field");
      check(d.crc32_local == w0.crc32_local && d.fnv1a == w0.fnv1a, "bank0 demand == sw(bank0)"); }
    wpu_pred_digest_sw(flat + 65536 + DATA, BLK, &want);
    check(wpu_predict_digest(&pred, DATA, BLK, 1, &d) >= 0 &&
          d.crc32_local == want.crc32_local, "bank1 demand == sw(bank1), no stale bank0");

    /* --- write-after-read hazard --- */
    { wpu_pred_digest_t stale;
      fresh_run();
      wpu_pred_digest_sw(flat + DATA, BLK, &stale); /* pre-overwrite digest */
      halt = build_hazard();
      (void)run_until(halt, 0, 2000000);
      wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
      wpu_pred_digest_sw(flat + DATA, BLK, &want);
      check(wpu_predict_digest(&pred, DATA, BLK, 0, &d) >= 0, "hazard demand ok");
      check(d.crc32_local == want.crc32_local && d.fnv1a == want.fnv1a,
            "hazard: demand == sw(post-overwrite bytes)");
      check(d.crc32_local != stale.crc32_local, "hazard: stale digest never served");
      check(pred.stats.invalidations >= 1, "hazard: watched write invalidated");
    }

    /* --- IRQ preemption mid-scan --- */
    fresh_run();
    flat[0xFFFE] = 0x00; flat[0xFFFF] = 0x09; /* handler $0900 */
    halt = build_irq();
    (void)run_until(halt, 4000, 2000000);
    wpu_predict_pump(&pred, WPU_PRED_QUEUE_DEPTH);
    check(flat[0x10] >= 1, "IRQ: handler ran (zp $10 incremented)");
    check(sn.stats.irq_boundaries >= 2, "IRQ: vector fetches classified as boundaries");
    check(pred.stats.invalidations >= 1, "IRQ: epoch invalidation recorded");
    wpu_pred_digest_sw(flat + DATA, BLK, &want);
    check(wpu_predict_digest(&pred, DATA, BLK, 0, &d) >= 0 &&
          d.crc32_local == want.crc32_local, "IRQ: post-preemption demand == sw");

    if (cpu) vrEmu6502Destroy(cpu);
    printf("wpu_emu65_snoop_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
